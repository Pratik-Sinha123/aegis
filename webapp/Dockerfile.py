# AEGIS Playground — multi-stage production image.
#
# Build context: REPOSITORY ROOT.
#   docker build -f webapp/Dockerfile.py -t aegis-playground .
# or: docker compose -f webapp/docker-compose.yml up --build
#
# Stage 1 compiles the audited C++ engines with the frozen CMakeLists.txt
# (only the aegis_play target; no engine semantics are touched).
# Stage 2 is a slim Python runtime serving the FastAPI backend and the
# static frontend. No user code ever executes at image build time — the
# only RUN step's smoke test feeds a fixed JSON literal to aegis_play.

# ------------------------------------------------------------- stage 1
FROM gcc:13-bookworm AS engine
WORKDIR /src

# gcc:13-bookworm ships the full toolchain but NOT cmake (caught by the
# first real Render build: "cmake: not found"). Install it explicitly.
RUN apt-get update \
 && apt-get install -y --no-install-recommends cmake \
 && rm -rf /var/lib/apt/lists/*

# CMake configure needs the test sources referenced by CMakeLists.txt.
COPY CMakeLists.txt ./
COPY include/ include/
COPY src/ src/
COPY tests/ tests/

RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
 && cmake --build build --target aegis_play -j"$(nproc)"

# Build-time smoke test: the binary must answer a fixed latency request.
RUN echo '{"samples":10,"legs":{"feed":{"mode":"fixed","ns":1},"decision":{"mode":"fixed","ns":1},"outbound":{"mode":"fixed","ns":1},"exchange":{"mode":"fixed","ns":1}}}' \
      | ./build/aegis_play latency | grep -q '"ok":true'

# ------------------------------------------------------------- stage 2
FROM python:3.12-slim-bookworm AS runtime
ENV PYTHONDONTWRITEBYTECODE=1 PYTHONUNBUFFERED=1
WORKDIR /opt/aegis

# The engine stage's newer libstdc++ (GLIBCXX_3.4.32) must travel with the
# binary: python:3.12-slim-bookworm ships 3.4.31 (caught live on Render:
# "GLIBCXX_3.4.32 not found"). Both stages are Debian 12 bookworm, so
# glibc itself matches — only libstdc++ differs.
COPY --from=engine /usr/lib/x86_64-linux-gnu/libstdc++.so.6* \
     /usr/lib/x86_64-linux-gnu/

COPY --from=engine /src/build/aegis_play /opt/aegis/bin/aegis_play

# Runtime smoke test: fails the BUILD if the binary cannot load its
# libraries. The engine-stage smoke test cannot catch a runtime-stage
# library mismatch — it runs against the build image's libraries.
RUN echo '{"samples":10,"legs":{"feed":{"mode":"fixed","ns":1},"decision":{"mode":"fixed","ns":1},"outbound":{"mode":"fixed","ns":1},"exchange":{"mode":"fixed","ns":1}}}' \
      | /opt/aegis/bin/aegis_play latency | grep -q '"ok":true'

COPY webapp/backend/requirements.txt webapp/backend/
RUN pip install --no-cache-dir -r webapp/backend/requirements.txt

COPY webapp/backend/ webapp/backend/
COPY webapp/frontend/ webapp/frontend/

# Data dir (uploads, run records) — mount a volume here in production.
ENV AEGIS_PLAY_BIN=/opt/aegis/bin/aegis_play \
    AEGIS_DATA_DIR=/data
RUN mkdir -p /data

EXPOSE 8000
HEALTHCHECK --interval=30s --timeout=5s --start-period=15s --retries=3 \
  CMD python -c "import urllib.request,sys; sys.exit(0 if urllib.request.urlopen('http://127.0.0.1:8000/api/health', timeout=4).status==200 else 1)"

WORKDIR /opt/aegis/webapp/backend
CMD ["uvicorn", "app:app", "--host", "0.0.0.0", "--port", "8000"]

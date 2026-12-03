"""AEGIS playground backend — configuration and safety limits.

All limits are conservative defaults; every one can be overridden via
environment variables for self-hosted deployments. The backend NEVER runs
shell commands with user input: the only subprocess it spawns is the
prebuilt aegis_play binary with a fixed argv and JSON on stdin.
"""

import os
import shutil
from pathlib import Path


def _int_env(name: str, default: int) -> int:
    raw = os.environ.get(name)
    if raw is None:
        return default
    try:
        return int(raw)
    except ValueError:
        return default


class Settings:
    """Runtime settings (env-overridable, frozen at import in app.py)."""

    def __init__(self) -> None:
        # --- binary discovery -------------------------------------------
        # AEGIS_PLAY_BIN: explicit path to the aegis_play executable.
        # AEGIS_PLAY_BIN_BUILDDIR: a CMake build dir containing aegis_play.
        # Fallback: auto-build into a scratch dir once at startup.
        env_bin = os.environ.get("AEGIS_PLAY_BIN")
        env_build = os.environ.get("AEGIS_PLAY_BIN_BUILDDIR")
        repo_root = Path(__file__).resolve().parents[2]  # aegis/
        self.repo_root = repo_root
        self.play_bin: Path | None = Path(env_bin) if env_bin else None
        self.play_build_dir: Path | None = Path(env_build) if env_build else None
        self.play_source: Path = repo_root / "src" / "play_cli.cpp"

        # --- storage ----------------------------------------------------
        # Datasets and run results live under a temp root; nothing is written
        # into the repository. Ephemeral by design (documented limitation).
        root = os.environ.get("AEGIS_DATA_DIR")
        self.data_root = Path(root) if root else Path(
            os.environ.get("TMPDIR", "/tmp")
        ) / "aegis-playground"
        self.data_root.mkdir(parents=True, exist_ok=True)

        # --- limits -----------------------------------------------------
        self.max_upload_bytes = _int_env("AEGIS_MAX_UPLOAD_BYTES", 20 * 1024 * 1024)
        self.max_rows = _int_env("AEGIS_MAX_ROWS", 200_000)
        self.preview_rows = 12
        self.max_orders_per_run = _int_env("AEGIS_MAX_ORDERS", 100_000)
        self.max_events_per_run = _int_env("AEGIS_MAX_EVENTS", 50_000)
        self.max_backfill_rows = _int_env("AEGIS_MAX_BACKFILL", 50_000)
        self.max_samples = _int_env("AEGIS_MAX_SAMPLES", 200_000)
        self.subprocess_timeout_s = float(
            os.environ.get("AEGIS_SUBPROCESS_TIMEOUT_S", "30")
        )
        self.max_live_runs = _int_env("AEGIS_MAX_LIVE_RUNS", 200)

        # --- public-exposure controls ----------------------------------
        # AEGIS_ACCESS_TOKEN: when set, every /api call except /api/health
        # requires this token (X-Access-Token header, or ?token= for
        # browser downloads). Default None = open (single-user local use).
        self.access_token = os.environ.get("AEGIS_ACCESS_TOKEN") or None
        # Max simultaneous engine subprocesses; excess runs get HTTP 429.
        self.max_concurrent_runs = _int_env("AEGIS_MAX_CONCURRENT_RUNS", 2)

    def ensure_dirs(self) -> None:
        for sub in ("datasets", "runs"):
            (self.data_root / sub).mkdir(parents=True, exist_ok=True)

    def find_binary(self) -> Path | None:
        """Locate aegis_play without ever compiling user-visible code."""
        if self.play_bin and self.play_bin.is_file():
            return self.play_bin
        if self.play_build_dir:
            cand = self.play_build_dir / "aegis_play"
            if cand.is_file():
                return cand
        for cand in (self.data_root / "bin" / "aegis_play",):
            if cand.is_file():
                return cand
        return None

    def scratch_build(self) -> Path | None:
        """One-shot scratch build of aegis_play (no user code involved).

        Uses CMake exactly as the frozen CMakeLists.txt defines it. Returns
        the binary path or None. Only invoked when no binary is found.
        """
        if shutil.which("cmake") is None or shutil.which("g++") is None:
            return None
        import subprocess
        import tempfile

        out = self.data_root / "bin"
        build = Path(tempfile.mkdtemp(prefix="aegis-cmake-"))
        try:
            subprocess.run(
                ["cmake", "-S", str(self.repo_root), "-B", str(build),
                 "-DCMAKE_BUILD_TYPE=Release"],
                check=True, capture_output=True, timeout=600,
            )
            subprocess.run(
                ["cmake", "--build", str(build), "--target", "aegis_play",
                 "-j4"],
                check=True, capture_output=True, timeout=1800,
            )
            out.mkdir(parents=True, exist_ok=True)
            dest = out / "aegis_play"
            shutil.copy2(build / "aegis_play", dest)
            return dest
        except Exception:
            return None


settings = Settings()

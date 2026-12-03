# AEGIS Playground — Deployment Guide

The app ships as a single Docker image (`webapp/Dockerfile.py`, build
context = repository root). It serves the frontend + API on port 8000
and exposes a public health endpoint at `/api/health` (usable as the
platform health check).

Generate an access token BEFORE deploying (public rule #1):

    openssl rand -hex 24        # or any long random string

For zero-downtime public TLS, the recommended pattern is Caddy in front
(see the snippet in webapp/README.md).

## Path A — Render.com (no credit card, ~10 minutes)

1. Sign in at https://dashboard.render.com with GitHub.
2. New + → Web Service → "Build and deploy from a Git repository" →
   connect GitHub and pick `Pratik-Sinha123/aegis`.
3. Settings:
   * Runtime: **Docker**
   * Dockerfile Path: `webapp/Dockerfile.py`
   * Docker Build Context: `.` (repository root)
   * Instance Type: Free (upgrade later if needed)
4. Environment → add `AEGIS_ACCESS_TOKEN` = your generated token.
5. Create Web Service. The first build compiles the C++ engines inside
   the image (expect several minutes).
6. Open your `https://<name>.onrender.com` URL: the page loads (the
   static shell is public), and on the first API call the app prompts
   once for the access token — paste the same one.

Free-tier caveats: the service sleeps after inactivity (first request
after a nap is slow) and uploads are ephemeral (by design). If the free
build stage runs out of memory compiling the engines, use Path B.

## Path B — VPS (Hetzner / DigitalOcean / Vultr, ~$4-6/month, needs a card)

1. Create the smallest Ubuntu 24.04 server; add your SSH key; note the
   public IP.
2. SSH in and install Docker:

       curl -fsSL https://get.docker.com | sh

3. Clone and run:

       git clone https://github.com/Pratik-Sinha123/aegis && cd aegis
       echo "AEGIS_ACCESS_TOKEN=<your-token>" > .env
       docker compose -f webapp/docker-compose.yml up --build -d

4. Open `http://<server-ip>:8000`, paste the token when prompted.
5. Firewall: allow 22/80/443 (and 8000 only if you skip Caddy). For
   HTTPS, put Caddy in front (snippet in webapp/README.md) and close
   8000 externally.

## Post-deploy checklist

* `GET /api/health` returns `{"ok": true, ...}` WITHOUT a token and
  does not leak internal paths in gated mode.
* `GET /api/samples` WITHOUT a token returns 401; WITH the token 200.
* The engine actually runs: load a sample and execute the Trades module.

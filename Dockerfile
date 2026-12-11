# anoa in a container: a headless WebKit browser with CDP, MCP, /view and the agent CLI on one port.
#
#   docker build -t anoa --build-arg ANOA_VERSION=v2.0.0 .
#   docker run --rm -p 9222:9222 anoa            # the token is in `docker logs`
#   docker exec <container> anoa open example.com --token <token>
#
# Installs the published release tarball, checked against the release's SHA256SUMS: the
# artifact users download is the artifact in the image. test/container.local.Dockerfile is
# the same image built from a checkout (for testing before a release); keep the two in step.

FROM debian:12-slim

# WebKitGTK + GTK, and Xvfb: under --headless with no DISPLAY anoa starts its own.
# hadolint ignore=DL3008
RUN set -eux; \
    apt-get update; \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        libwebkit2gtk-4.1-0 libgtk-3-0 xvfb xauth fonts-dejavu-core ca-certificates curl; \
    rm -rf /var/lib/apt/lists/*

# Pin a version (v2.0.0 or 2.0.0) for a reproducible image; container.yml always passes one.
ARG ANOA_VERSION=latest
ARG ANOA_REPO=porcupine-md/anoa-browser
# Test-only: fetch <url>/<asset> and <url>/SHA256SUMS from somewhere else (a fake release).
ARG ANOA_BASE_URL=
ARG TARGETARCH
RUN set -eux; \
    arch="${TARGETARCH:-$(dpkg --print-architecture)}"; \
    case "$arch" in \
        amd64) asset=anoa-linux-x86_64.tar.gz ;; \
        arm64) asset=anoa-linux-aarch64.tar.gz ;; \
        *) echo "no anoa release for $arch" >&2; exit 1 ;; \
    esac; \
    case "$ANOA_VERSION" in \
        latest) base="https://github.com/${ANOA_REPO}/releases/latest/download" ;; \
        v*) base="https://github.com/${ANOA_REPO}/releases/download/${ANOA_VERSION}" ;; \
        *) base="https://github.com/${ANOA_REPO}/releases/download/v${ANOA_VERSION}" ;; \
    esac; \
    if [ -n "$ANOA_BASE_URL" ]; then base="${ANOA_BASE_URL%/}"; fi; \
    tmp="$(mktemp -d)"; cd "$tmp"; \
    curl -fsSL --retry 3 -o "$asset" "$base/$asset"; \
    curl -fsSL --retry 3 -o SHA256SUMS "$base/SHA256SUMS"; \
    grep " \*\?${asset}\$" SHA256SUMS | sha256sum -c -; \
    tar -xzf "$asset" anoa; \
    install -m 0755 anoa /usr/local/bin/anoa; \
    cd /; rm -rf "$tmp"

# ── From here on identical to test/container.local.Dockerfile ──
# NO_AT_BRIDGE: no accessibility bus in a container, and GTK warns about it on every start.
ENV LANG=C.UTF-8 NO_AT_BRIDGE=1
# Not root: the browser renders untrusted pages.
RUN useradd --create-home --uid 1000 anoa && anoa --version
USER anoa
WORKDIR /home/anoa
EXPOSE 9222
# Listening on every interface so `-p 9222:9222` reaches it, hence never without a token:
# `--auth-token auto` makes one at every start and prints it (`  token  <hex>`) with the /view
# and /mcp links in `docker logs`. Pass your own `--auth-token <secret>` to pin one.
ENTRYPOINT ["anoa"]
CMD ["--headless", "--port", "9222", "--bind", "0.0.0.0", "--auth-token", "auto"]

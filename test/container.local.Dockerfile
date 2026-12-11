# The container image of ./Dockerfile, but with anoa built from this checkout instead of
# downloaded from a release: proves the image before there is a release to put in it.
#
#   docker build -f test/container.local.Dockerfile -t anoa:test .
#   test/container_e2e.sh anoa:test
#
# The runtime stage must stay identical to ./Dockerfile apart from where the binary comes from.

FROM debian:12-slim AS build
# hadolint ignore=DL3008
RUN set -eux; \
    apt-get update; \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        build-essential cmake pkg-config libwebkit2gtk-4.1-dev libgtk-3-dev zlib1g-dev; \
    rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY third_party third_party
COPY src src
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j"$(nproc)" --target anoa

FROM debian:12-slim

# hadolint ignore=DL3008
RUN set -eux; \
    apt-get update; \
    DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        libwebkit2gtk-4.1-0 libgtk-3-0 xvfb xauth fonts-dejavu-core ca-certificates curl; \
    rm -rf /var/lib/apt/lists/*

COPY --from=build /src/build/anoa /usr/local/bin/anoa

# ── From here on identical to ./Dockerfile ──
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

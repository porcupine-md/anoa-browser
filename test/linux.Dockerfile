# Linux build + test image (WebKitGTK backend under Xvfb).
#   docker build -f test/linux.Dockerfile -t anoa-linux .
#   docker run --rm anoa-linux
FROM ubuntu:24.04
ENV DEBIAN_FRONTEND=noninteractive NO_AT_BRIDGE=1
RUN apt-get update && apt-get install -y --no-install-recommends \
      build-essential cmake pkg-config libwebkit2gtk-4.1-dev libgtk-3-dev \
      xvfb xauth dbus-x11 ca-certificates fonts-dejavu-core python3 \
    && rm -rf /var/lib/apt/lists/*
COPY --from=node:22-bookworm-slim /usr/local/bin/node /usr/local/bin/node
COPY --from=node:22-bookworm-slim /usr/local/lib/node_modules/npm /usr/local/lib/node_modules/npm
RUN ln -s /usr/local/lib/node_modules/npm/bin/npm-cli.js /usr/local/bin/npm
WORKDIR /src
COPY test/package.json test/package-lock.json test/
RUN cd test && npm ci --ignore-scripts
COPY CMakeLists.txt ./
COPY third_party third_party
COPY src src
COPY test/terminal_unit.cpp test/import_unit.cpp test/
RUN cmake -S . -B build && cmake --build build -j"$(nproc)" --target anoa terminal-unit import-unit
COPY test/*.mjs test/
COPY test/mcp test/mcp
# Headless suites run with no DISPLAY at all (anoa starts its own Xvfb); only the windowed
# smoke/playwright run needs xvfb-run.
CMD ["sh", "-c", "./build/terminal-unit && ./build/import-unit && cd test && test -z \"$DISPLAY\" && node transport.mjs && node --test --test-timeout=60000 agent_cli.test.mjs && node --test --test-timeout=60000 v1compat.test.mjs && node --test --test-timeout=60000 cookies_import.test.mjs && node node_modules/vitest/vitest.mjs run && node mcp_stdio.mjs && node phase3.mjs && node sweep.mjs && node screencast.mjs && node viewer.mjs && node inspect.mjs && node remote.mjs && node parallel.mjs && node terminal.mjs && ANOA_HEADLESS=1 node smoke.mjs && ANOA_HEADLESS=1 node playwright.mjs && xvfb-run -a -s '-screen 0 1600x1200x24' dbus-run-session -- sh -c 'node smoke.mjs && node playwright.mjs && ANOA_HEADLESS=0 node screencast.mjs'"]

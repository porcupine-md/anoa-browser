# anoa-engine vs camofox-browser, one container so both share the machine, kernel and Xvfb.
#   docker build -f test/linux.Dockerfile -t anoa-linux <anoa-engine>      (anoa-engine build + WebKitGTK + node)
#   docker build -f camofox.Dockerfile -t anoa-camofox-bench <dir holding camofox-browser/>
FROM anoa-linux
RUN apt-get update && apt-get install -y --no-install-recommends \
      libdbus-glib-1-2 libxt6t64 libasound2t64 libx11-xcb1 libxcomposite1 libxcursor1 libxdamage1 libxfixes3 \
      libxi6 libxrandr2 libxrender1 libxss1 libxtst6 libegl1 libgl1-mesa-dri libgbm1 fonts-liberation fontconfig \
      curl unzip python3 procps \
    && rm -rf /var/lib/apt/lists/*
# camofox's openclaw dependency wants Node >= 24.16; anoa-engine does not use Node at all.
RUN rm -rf /usr/local/lib/node_modules/npm
COPY --from=node:24-bookworm-slim /usr/local/bin/node /usr/local/bin/node
COPY --from=node:24-bookworm-slim /usr/local/lib/node_modules/npm /usr/local/lib/node_modules/npm
ENV CAMOFOX_CRASH_REPORT_ENABLED=false
COPY camofox-browser /camofox
RUN cd /camofox && npm ci --no-audit --no-fund

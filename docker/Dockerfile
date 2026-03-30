# DCP runtime image (legacy workflow: host build + docker/output from build-image.sh legacy)
# For reproducible builds use: docker/scripts/build-image.sh container
FROM ubuntu:24.04
LABEL maintainer="dcp-team"
LABEL description="DCP runtime image (pre-built artifacts in docker/output)"

ENV DEBIAN_FRONTEND=noninteractive

# Runtime libraries only (avoid *-dev in production image).
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    curl \
    libsqlite3-0 \
    libyaml-cpp0.8 \
    libuuid1 \
    libgflags2.2 \
    libprotobuf32t64 \
    libssl3t64 \
    zlib1g \
    && rm -rf /var/lib/apt/lists/*

RUN mkdir -p /app/master/bin /app/master/lib \
    /app/worker/bin /app/worker/lib \
    /app/worker/plugins/bellhop/bin \
    /app/plugins /app/outputs /app/logs /app/config

COPY output/master/bin/* /app/master/bin/
COPY output/master/lib/* /app/master/lib/
COPY output/master/run.sh /app/master/run.sh
COPY output/worker/bin/* /app/worker/bin/
COPY output/worker/lib/* /app/worker/lib/
COPY output/worker/run.sh /app/worker/run.sh
COPY output/worker/plugins/bellhop/bin/* /app/worker/plugins/bellhop/bin/
COPY output/worker/plugins/bellhop/plugin.yaml /app/worker/plugins/bellhop/

COPY config/ /app/config/
COPY scripts/ /app/scripts/

RUN rm -f /app/master/lib/libc.so.6 /app/worker/lib/libc.so.6 2>/dev/null || true \
    && chmod +x /app/scripts/*.sh 2>/dev/null || true

WORKDIR /app

CMD ["/app/scripts/start.sh"]

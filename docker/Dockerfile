# DCP (Distributed Compute Platform) runtime image
# Uses separate build approach: build on host, copy artifacts to this image
FROM ubuntu:24.04
LABEL maintainer="dcp-team"
LABEL description="DCP (Distributed Compute Platform) runtime image"

# Install minimal runtime dependencies only
# Note: All DCP-specific libraries (libbrpc, libprotobuf, libgflags, etc.) are bundled in the lib/ directories
RUN apt-get update && apt-get install -y \
    libgflags-dev libprotobuf-dev libyaml-cpp-dev \
    libsqlite3-dev uuid libeigen3-dev && \
    rm -rf /var/lib/apt/lists/*

# Create application directories
RUN mkdir -p /app/master/bin /app/master/lib \
    /app/worker/bin /app/worker/lib \
    /app/worker/plugins/bellhop/bin \
    /app/plugins /app/outputs /app/logs /app/config

# Copy pre-built artifacts (from docker/output/ after build-image.sh extracts the package)
COPY output/master/bin/* /app/master/bin/
COPY output/master/lib/* /app/master/lib/
COPY output/master/run.sh /app/master/run.sh
COPY output/worker/bin/* /app/worker/bin/
COPY output/worker/lib/* /app/worker/lib/
COPY output/worker/run.sh /app/worker/run.sh
COPY output/worker/plugins/bellhop/bin/* /app/worker/plugins/bellhop/bin/
COPY output/worker/plugins/bellhop/plugin.yaml /app/worker/plugins/bellhop/

# Copy configuration (can be overridden via volumes)
COPY config/ /app/config/

# Remove bundled libc.so.6 - use system glibc instead (avoids symbol conflicts)
RUN rm -f /app/master/lib/libc.so.6 /app/worker/lib/libc.so.6

# Set working directory
WORKDIR /app

# Default CMD
CMD ["/app/scripts/start.sh"]

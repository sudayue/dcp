# -----------------------------------------------------------------------------
# DCP 运行镜像（Legacy 流程）
# - 在宿主机编译后，将产物置于 docker/output/（或构建脚本约定的 output/），本文件将 output 打入镜像。
# - 可复现的一体化构建请用：docker/scripts/build-image.sh（基于 docker/Dockerfile.build），与本文 ubuntu 版本、依赖版本可能不同，勿混用同一套缓存预期。
# -----------------------------------------------------------------------------
# DCP runtime image (legacy workflow: host build + docker/output from build-image.sh legacy)
# For reproducible builds use: docker/scripts/build-image.sh (Dockerfile.build targets)
FROM ubuntu:24.04
LABEL maintainer="dcp-team"
LABEL description="DCP runtime image (pre-built artifacts in docker/output)"

ENV DEBIAN_FRONTEND=noninteractive

# 仅运行时库（生产镜像不装 *-dev）；与 DCP/brpc 及插件链接所需一致。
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

# 应用目录布局：master/worker 二进制与插件、配置与脚本挂载点。
RUN mkdir -p /app/master/bin /app/master/lib \
    /app/worker/bin /app/worker/lib \
    /app/worker/plugins/bellhop/bin \
    /app/plugins /app/outputs /app/logs /app/config

# 自宿主机构建产物复制（路径相对 build context，通常从仓库根构建且 output 已生成）。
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

# 若打包误带入 libc.so.6，运行时会覆盖动态链接器解析，可能导致崩溃；显式删除。
# 辅助脚本需可执行。
RUN rm -f /app/master/lib/libc.so.6 /app/worker/lib/libc.so.6 2>/dev/null || true \
    && chmod +x /app/scripts/*.sh 2>/dev/null || true

WORKDIR /app

# 默认入口：统一拉起 master+worker；compose 或单容器可覆盖 command。
CMD ["/app/scripts/start.sh"]

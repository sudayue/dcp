# aarch64 仿真构建：调用方必须指定 --platform linux/arm64；构建内再次核验。
FROM docker.m.daocloud.io/library/ubuntu:24.04 AS arm_sources
ARG TARGETARCH
ARG CACHE_ARCH
ENV DEBIAN_FRONTEND=noninteractive
RUN test "$TARGETARCH" = arm64 && test "$(uname -m)" = aarch64
RUN apt-get update && apt-get install -y --no-install-recommends build-essential ninja-build ca-certificates python3 python3-venv git pkg-config autoconf automake libtool perl patch \
    && rm -rf /var/lib/apt/lists/*
ARG PIP_INDEX_URL=https://pypi.org/simple
COPY conan/CONAN_VERSION /tmp/CONAN_VERSION
RUN python3 -m venv /opt/dcp-build-tools
ENV PATH="/opt/dcp-build-tools/bin:${PATH}"
RUN python3 -m pip install --index-url "$PIP_INDEX_URL" --no-cache-dir --timeout 180 --retries 5 \
    "conan==$(cat /tmp/CONAN_VERSION)" cmake==3.28.4
WORKDIR /workspace/dcp
COPY . /workspace/dcp/
RUN conan profile detect --force
# 源码缓存可来自x86_64，目标包全部按armv8重建；版本始终读取VERSION。
RUN version=$(cat VERSION) && cache_arch="${CACHE_ARCH:-$(uname -m)}" \
    && cache=".cache/source/dcp_source_cache_v${version}_${cache_arch}_release.tgz" \
    && test -f "$cache" && sha256sum -c "$cache.sha256" && conan cache restore "$cache"
FROM arm_sources AS verification
RUN DCP_USE_OFFLINE_ENV=0 python3 scripts/build/dependencies.py prepare \
    && conan install . -of=build/release -s build_type=Release -pr=default -pr=conan/profiles/aarch64 \
        -o "&:plugins=acoustic,model" -o "openssl/*:no_asm=True" --build='*' --no-remote -c tools.build:jobs=4 \
    && cmake -S . -B build/release -G Ninja -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_TOOLCHAIN_FILE=build/release/conan_toolchain.cmake -DBUILD_TESTING=ON -DDCP_PLUGINS='acoustic;model' \
    && cmake --build build/release -j4 --target dcp_platform dcp_plugin_host dcp_acoustic_abi dcp_model_abi \
        dcp_test_algo \
    && python3 scripts/ci/check-aarch64-artifacts.py --build-dir build/release

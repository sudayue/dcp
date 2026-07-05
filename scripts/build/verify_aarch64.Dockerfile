# DCP Phase 3 验证：aarch64 QEMU 环境离线构建测试
#
# 用法：
#   1. x86_64 联网机先运行: ./scripts/build/prepare_source_cache.sh release amd64
#   2. 然后: docker build -f scripts/build/verify_aarch64.Dockerfile -t dcp-verify-aarch64 .
#
# 验证点：
#   - conan cache restore 在 aarch64 上能恢复 x86_64 生成的 cache
#   - conan install --build='*' 在 aarch64 上能从源码编译所有依赖
#   - DCP 在 aarch64 上编译通过
#   - DCP 测试通过

FROM docker.m.daocloud.io/library/ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive

# ---- 编译工具链 + Conan 2 + 现代 CMake ----
# 通过 pip 安装现代 CMake（≥3.28）：DCP 的 dcp:: 别名需对非 GLOBAL IMPORTED 目标创建
# ALIAS，CMake <3.24 不支持；手动提升 IMPORTED_GLOBAL 会破坏 include 传递。
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential \
    libc6-dev \
    ninja-build \
    ca-certificates \
    python3 \
    python3-pip \
    python3-venv \
    && pip3 install --no-cache-dir conan==2.29.1 cmake \
    && rm -rf /var/lib/apt/lists/*

# ---- Conan 默认 profile（aarch64） ----
RUN conan profile detect --force

WORKDIR /workspace/dcp

# ---- 复制源码和缓存 ----
COPY . /workspace/dcp/
COPY .cache/source/dcp_source_cache_v2.1.0_amd64_release.tgz /tmp/
COPY .cache/source/dcp_source_cache_v2.1.0_amd64_release.tgz.sha256 /tmp/

# ---- 验证流程 ----

# QEMU 用户态模拟下 ARMv8 汇编指令不稳定，openssl 禁 ASM 走纯 C 路径
# 真机 aarch64 无需 -o openssl/*:no_asm=True

RUN set -e && \
    echo "=== Step 1: sha256 校验 ===" && \
    sha256sum -c /tmp/dcp_source_cache_v2.1.0_amd64_release.tgz.sha256 && \
    echo "" && \
    echo "=== Step 2: 恢复 Conan cache ===" && \
    conan cache restore /tmp/dcp_source_cache_v2.1.0_amd64_release.tgz && \
    echo "" && \
    echo "=== Step 3: conan export brpc recipe ===" && \
    conan export conan/recipes/brpc/all --version=1.17.0 && \
    echo "" && \
    echo "=== Step 4: conan install --build='*'（aarch64 源码编译，no_asm） ===" && \
    conan install . \
      -of=build/release \
      -s build_type=Release \
      -pr=default \
      -pr=conan/profiles/aarch64 \
      -o "openssl/*:no_asm=True" \
      --build='*' && \
    echo "" && \
    echo "=== Step 5: CMake 构建 ===" && \
    cmake -S . -B build/release -G Ninja \
      -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=build/release/conan_toolchain.cmake \
      -DBUILD_TESTING=ON && \
    cmake --build build/release -j"$(nproc)" && \
    echo "" && \
    echo "=== Step 6: 运行测试 ===" && \
    cd build/release && ctest --output-on-failure -j"$(nproc)" && \
    echo "" && \
    echo "=== Phase 3 aarch64 验证通过! ==="

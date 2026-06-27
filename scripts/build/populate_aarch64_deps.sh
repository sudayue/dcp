#!/bin/bash
# populate_aarch64_deps.sh — 在宿主机上运行
# 从 Docker 镜像中提取 ARM64 依赖库，填充到 third_party/libs/aarch64/。
#
# 用法：
#   ./scripts/populate_aarch64_deps.sh [image_name]
#
# 前置条件：
#   1. 已构建 dcp-build-ubuntu2404-aarch64 镜像
#   2. 或已通过 docker load 加载离线镜像包
#
# 示例：
#   ./scripts/populate_aarch64_deps.sh dcp-build-ubuntu2404-aarch64:latest

set -euo pipefail

IMAGE="${1:-dcp-build-ubuntu2404-aarch64:latest}"
DCP_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUTPUT="${DCP_ROOT}/third_party/libs/aarch64"
TOOLS_DIR="${DCP_ROOT}/third_party/tools/aarch64"

echo "=== 从 Docker 镜像提取 ARM64 依赖库 ==="
echo "镜像: ${IMAGE}"
echo "输出: ${OUTPUT}"
echo ""

# 验证镜像存在
if ! docker image inspect "${IMAGE}" >/dev/null 2>&1; then
    echo "错误：镜像 ${IMAGE} 不存在。"
    echo "请先构建：docker build -t ${IMAGE} -f docker/Dockerfile.ubuntu2404-aarch64 ."
    exit 1
fi

# 验证镜像架构
IMAGE_ARCH=$(docker inspect "${IMAGE}" --format '{{.Architecture}}')
if [ "${IMAGE_ARCH}" != "arm64" ]; then
    echo "警告：镜像架构为 ${IMAGE_ARCH}，预期 arm64。"
    echo "提取的 .so 文件将不是 ARM64 架构，无法在 ARM64 机器上运行。"
    echo ""
    read -r -p "是否继续？[y/N] " answer
    if [ "${answer}" != "y" ] && [ "${answer}" != "Y" ]; then
        exit 1
    fi
fi

# ---------- 辅助函数 ----------
extract() {
    local src="$1"
    local dest="$2"
    mkdir -p "$(dirname "${dest}")"
    echo "  ${src} -> ${dest}"
    docker run --rm --entrypoint="" "${IMAGE}" cat "${src}" > "${dest}"
}

# ---------- brpc ----------
echo "--- brpc ---"
extract /usr/local/lib/libbrpc.so   "${OUTPUT}/brpc/libbrpc.so"
extract /usr/local/lib/libbrpc.a    "${OUTPUT}/brpc/libbrpc.a"

# ---------- gflags ----------
echo "--- gflags ---"
extract /usr/lib/aarch64-linux-gnu/libgflags.so.2.2.2 "${OUTPUT}/gflags/libgflags.so.2.2.2"
cd "${OUTPUT}/gflags"
ln -sf libgflags.so.2.2.2 libgflags.so
ln -sf libgflags.so.2.2.2 libgflags.so.2.2

# ---------- leveldb ----------
echo "--- leveldb ---"
extract /usr/lib/aarch64-linux-gnu/libleveldb.so.1.23.0 "${OUTPUT}/leveldb/libleveldb.so.1.23.0"
cd "${OUTPUT}/leveldb"
ln -sf libleveldb.so.1.23.0 libleveldb.so
ln -sf libleveldb.so.1.23.0 libleveldb.so.1

# ---------- protobuf ----------
echo "--- protobuf ---"
extract /usr/lib/aarch64-linux-gnu/libprotobuf.so.3.21.12.0 "${OUTPUT}/protobuf/libprotobuf.so.3.21.12.0"
cd "${OUTPUT}/protobuf"
ln -sf libprotobuf.so.3.21.12.0 libprotobuf.so
ln -sf libprotobuf.so.3.21.12.0 libprotobuf.so.32

# ---------- yaml-cpp ----------
echo "--- yaml-cpp ---"
extract /usr/lib/aarch64-linux-gnu/libyaml-cpp.so.0.8.0 "${OUTPUT}/yaml-cpp/libyaml-cpp.so.0.8.0"
cd "${OUTPUT}/yaml-cpp"
ln -sf libyaml-cpp.so.0.8.0 libyaml-cpp.so
ln -sf libyaml-cpp.so.0.8.0 libyaml-cpp.so.0.8

# ---------- OpenSSL ----------
echo "--- openssl ---"
extract /usr/lib/aarch64-linux-gnu/libssl.so.3    "${OUTPUT}/openssl/libssl.so.3"
extract /usr/lib/aarch64-linux-gnu/libcrypto.so.3 "${OUTPUT}/openssl/libcrypto.so.3"
cd "${OUTPUT}/openssl"
ln -sf libssl.so.3 libssl.so
ln -sf libcrypto.so.3 libcrypto.so

# ---------- zlib ----------
echo "--- zlib ---"
extract /usr/lib/aarch64-linux-gnu/libz.so.1.3 "${OUTPUT}/zlib/libz.so.1.3"
cd "${OUTPUT}/zlib"
ln -sf libz.so.1.3 libz.so
ln -sf libz.so.1.3 libz.so.1

# ---------- protoc ----------
echo "--- protoc ---"
mkdir -p "${TOOLS_DIR}"
extract /usr/bin/protoc "${TOOLS_DIR}/protoc"
chmod +x "${TOOLS_DIR}/protoc"

# ========== 验证 ==========
echo ""
echo "=== 验证 ==="
echo "架构检查："
file "${OUTPUT}/brpc/libbrpc.so" | grep -q 'ARM aarch64' && echo "  ✓ ARM aarch64" || echo "  ✗ 非 ARM 架构！"
echo ""
echo "protoc 版本："
"${TOOLS_DIR}/protoc" --version 2>/dev/null || echo "  (无法在当前架构执行 ARM64 protoc，这是预期行为)"
echo ""
echo "=== 完成 ==="
echo "依赖库已填充到 ${OUTPUT}"
echo "现在可以在 ARM64 机器上执行："
echo "  cmake -S . -B build/debug -G Ninja -DCMAKE_BUILD_TYPE=Debug"
echo "  cmake --build build/debug -j\$(nproc)"

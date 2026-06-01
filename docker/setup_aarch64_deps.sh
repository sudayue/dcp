#!/bin/bash
# setup_aarch64_deps.sh — 在 Docker 容器内运行
# 将系统安装的依赖库复制到 DCP 项目的 third_party/libs/aarch64/ 目录
#
# 用法（容器内）：
#   cd /workspace && setup_aarch64_deps.sh

set -eu

ARCH_LIBDIR=/usr/lib/aarch64-linux-gnu
DCP_ROOT="${DCP_ROOT:-/workspace}"
OUTPUT="${DCP_ROOT}/third_party/libs/aarch64"
TOOLS_DIR="${DCP_ROOT}/third_party/tools/aarch64"

echo "=== 填充 ARM64 依赖库到 ${OUTPUT} ==="

copy_lib() {
    local src="$1" dest_dir="$2"
    shift 2
    mkdir -p "${dest_dir}"
    local bn; bn=$(basename "${src}")
    cp -vL "${src}" "${dest_dir}/${bn}"
    local cwd; cwd=$(pwd); cd "${dest_dir}"
    for name in "$@"; do
        ln -sf "${bn}" "${name}"
        echo "  ${name} -> ${bn}"
    done
    cd "${cwd}"
}

# brpc（Stage 1 编译的共享库，已由 Dockerfile COPY 到 /usr/local/lib）
echo "--- brpc ---"
copy_lib /usr/local/lib/libbrpc.so "${OUTPUT}/brpc"

# gflags
echo "--- gflags ---"
copy_lib "${ARCH_LIBDIR}/libgflags.so.2.2.2" "${OUTPUT}/gflag" libgflags.so libgflags.so.2.2

# leveldb
echo "--- leveldb ---"
copy_lib "${ARCH_LIBDIR}/libleveldb.so.1.23.0" "${OUTPUT}/leveldb" libleveldb.so libleveldb.so.1

# protobuf
echo "--- protobuf ---"
copy_lib "${ARCH_LIBDIR}/libprotobuf.so.32.0.12" "${OUTPUT}/protobuf" libprotobuf.so libprotobuf.so.32

# yaml-cpp
echo "--- yaml-cpp ---"
copy_lib "${ARCH_LIBDIR}/libyaml-cpp.so.0.8.0" "${OUTPUT}/yaml-cpp" libyaml-cpp.so libyaml-cpp.so.0.8

# OpenSSL
echo "--- openssl ---"
copy_lib "${ARCH_LIBDIR}/libssl.so.3"    "${OUTPUT}/openssl" libssl.so
copy_lib "${ARCH_LIBDIR}/libcrypto.so.3" "${OUTPUT}/openssl" libcrypto.so

# zlib
echo "--- zlib ---"
copy_lib "${ARCH_LIBDIR}/libz.so.1.3" "${OUTPUT}/zlib" libz.so libz.so.1

# protoc
echo "--- protoc ---"
mkdir -p "${TOOLS_DIR}"
cp -vL "$(which protoc)" "${TOOLS_DIR}/protoc"
chmod +x "${TOOLS_DIR}/protoc"

echo ""
echo "=== 填充完成 ==="

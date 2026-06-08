#!/bin/bash
# build_offline.sh — 离线环境全源码编译 DCP（x86_64 / aarch64 自适应）
#
# 前置条件（Ubuntu 20.04+）：
#   sudo apt-get install -y build-essential cmake   # 只需 g++/make/cmake
#
# 用法：
#   ./scripts/build/build_offline.sh [release|debug] [--skip-deps] [-j<N>]
#
# 选项：
#   release|debug   构建类型（默认 release）
#   --skip-deps     跳过第三方库编译，仅编译 DCP（适用于迭代开发）
#   -j<N>           并行编译任务数（默认 $(nproc)）
#
# 首次执行应完整编译第三方库（7~15 分钟），后续 DCP 代码迭代可用 --skip-deps 秒级编译。
#
# 脚本会自动检测当前 CPU 架构并按序从源码编译：
#   zlib → protobuf(含protoc) → gflags → openssl → leveldb → yaml-cpp → brpc → DCP
# 全部产物安装在 third_party/build/<arch>/，不污染系统路径。

set -euo pipefail

BUILD_TYPE="release"
NPROC="$(nproc)"
SKIP_DEPS="false"

while [[ $# -gt 0 ]]; do
    case "$1" in
        release|debug)
            BUILD_TYPE="$1"
            shift
            ;;
        --skip-deps)
            SKIP_DEPS="true"
            shift
            ;;
        -j*)
            NPROC="${1#-j}"
            shift
            ;;
        *)
            echo "未知参数: $1"
            echo "用法: $0 [release|debug] [--skip-deps] [-j<N>]"
            exit 1
            ;;
    esac
done

# ============================================================
# 架构检测
# ============================================================
ARCH=$(uname -m)
case "${ARCH}" in
    x86_64|amd64)
        DCP_ARCH="x86_64"
        OPENSSL_TARGET="linux-x86_64"
        ;;
    aarch64|arm64)
        DCP_ARCH="aarch64"
        OPENSSL_TARGET="linux-aarch64"
        ;;
    *)
        echo "错误：不支持的架构 ${ARCH}，仅支持 x86_64 / aarch64"
        exit 1
        ;;
esac

# 编译器指定：通过 CC / CXX 环境变量指定 gcc/g++ 路径，如：
#   CC=/usr/bin/gcc-11 CXX=/usr/bin/g++-11 ./scripts/build/build_offline.sh
# 未设置时使用系统默认 cc/c++
: "${CC:=cc}"
: "${CXX:=c++}"
export CC CXX

DCP_ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
SRC_DIR="${DCP_ROOT}/third_party/src"
PREFIX="${DCP_ROOT}/third_party/build/${DCP_ARCH}"
OUTPUT="${DCP_ROOT}/third_party/libs/${DCP_ARCH}"
TOOLS_DIR="${DCP_ROOT}/third_party/tools/${DCP_ARCH}"

export PATH="${PREFIX}/bin:${PATH}"
export PKG_CONFIG_PATH="${PREFIX}/lib/pkgconfig:${PREFIX}/lib64/pkgconfig:${PKG_CONFIG_PATH:-}"

mkdir -p "${PREFIX}" "${OUTPUT}" "${TOOLS_DIR}"

# 检查系统工具
for cmd in cmake make g++; do
    if ! command -v "$cmd" &>/dev/null; then
        echo "错误：缺少系统工具 $cmd，请先安装 build-essential cmake"
        exit 1
    fi
done

echo "============================================"
echo "DCP ${DCP_ARCH} 离线全源码编译"
echo "架构: ${DCP_ARCH}"
echo "源码目录: ${SRC_DIR}"
echo "安装前缀: ${PREFIX}"
echo "构建类型: ${BUILD_TYPE}"
echo "并行数:   ${NPROC}"
echo "跳过三方: ${SKIP_DEPS}"
echo "============================================"

# ============================================================
# 第三方依赖编译（--skip-deps 时跳过）
# ============================================================
if [[ "${SKIP_DEPS}" == "true" ]]; then
    echo ""
    echo "========== 跳过第三方库编译 =========="
    echo "使用已有的 ${PREFIX} 下的预编译库"
else

# ============================================================
# 1. zlib 1.3
# ============================================================
echo ""
echo "========== [1/7] zlib 1.3 =========="
BUILD_DIR="/tmp/dcp-zlib-build"
rm -rf "${BUILD_DIR}" && mkdir -p "${BUILD_DIR}" && cd "${BUILD_DIR}"
tar xzf "${SRC_DIR}/zlib-1.3.tar.gz" --strip-components=1
mkdir build && cd build
cmake .. -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="${PREFIX}"
cmake --build . -j"${NPROC}"
cmake --install .
rm -rf "${BUILD_DIR}"

# ============================================================
# 2. protobuf 3.21.12（含 protoc）
# ============================================================
echo ""
echo "========== [2/7] protobuf 3.21.12 =========="
BUILD_DIR="/tmp/dcp-protobuf-build"
rm -rf "${BUILD_DIR}" && mkdir -p "${BUILD_DIR}" && cd "${BUILD_DIR}"
tar xzf "${SRC_DIR}/protobuf-3.21.12.tar.gz" --strip-components=1
mkdir build && cd build
cmake .. -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="${PREFIX}" \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -Dprotobuf_BUILD_TESTS=OFF \
    -Dprotobuf_BUILD_SHARED_LIBS=ON
cmake --build . -j"${NPROC}"
cmake --install .
rm -rf "${BUILD_DIR}"

# ============================================================
# 3. gflags 2.2.2
# ============================================================
echo ""
echo "========== [3/7] gflags 2.2.2 =========="
BUILD_DIR="/tmp/dcp-gflags-build"
rm -rf "${BUILD_DIR}" && mkdir -p "${BUILD_DIR}" && cd "${BUILD_DIR}"
tar xzf "${SRC_DIR}/gflags-2.2.2.tar.gz" --strip-components=1
mkdir build && cd build
cmake .. -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="${PREFIX}" \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DBUILD_SHARED_LIBS=ON \
    -DBUILD_STATIC_LIBS=OFF \
    -DBUILD_gflags_nothreads_LIB=OFF \
    -DINSTALL_HEADERS=ON
cmake --build . -j"${NPROC}"
cmake --install .
# 兼容性：brpc 使用 #include <gflags/xxx.h>（复数），修正目录名
if [[ -d "${PREFIX}/include/gflags" && ! -d "${PREFIX}/include/gflag" ]]; then
    ln -sf gflags "${PREFIX}/include/gflag"
elif [[ -d "${PREFIX}/include/gflag" && ! -d "${PREFIX}/include/gflags" ]]; then
    ln -sf gflag "${PREFIX}/include/gflags"
fi
rm -rf "${BUILD_DIR}"

# ============================================================
# 4. OpenSSL 3.0.13
# ============================================================
echo ""
echo "========== [4/7] openssl 3.0.13 =========="
BUILD_DIR="/tmp/dcp-openssl-build"
rm -rf "${BUILD_DIR}" && mkdir -p "${BUILD_DIR}" && cd "${BUILD_DIR}"
tar xzf "${SRC_DIR}/openssl-3.0.13.tar.gz" --strip-components=1
./Configure ${OPENSSL_TARGET} \
    --prefix="${PREFIX}" \
    --release \
    --openssldir="${PREFIX}/ssl" \
    no-tests \
    shared
make -j"${NPROC}"
make install_sw
rm -rf "${BUILD_DIR}"

# ============================================================
# 5. leveldb 1.23
# ============================================================
echo ""
echo "========== [5/7] leveldb 1.23 =========="
BUILD_DIR="/tmp/dcp-leveldb-build"
rm -rf "${BUILD_DIR}" && mkdir -p "${BUILD_DIR}" && cd "${BUILD_DIR}"
tar xzf "${SRC_DIR}/leveldb-1.23.tar.gz" --strip-components=1
mkdir build && cd build
cmake .. -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="${PREFIX}" \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DLEVELDB_BUILD_TESTS=OFF \
    -DLEVELDB_BUILD_BENCHMARKS=OFF \
    -DBUILD_SHARED_LIBS=ON
cmake --build . -j"${NPROC}"
cmake --install .
rm -rf "${BUILD_DIR}"

# ============================================================
# 6. yaml-cpp 0.8.0
# ============================================================
echo ""
echo "========== [6/7] yaml-cpp 0.8.0 =========="
BUILD_DIR="/tmp/dcp-yamlcpp-build"
rm -rf "${BUILD_DIR}" && mkdir -p "${BUILD_DIR}" && cd "${BUILD_DIR}"
tar xzf "${SRC_DIR}/yaml-cpp-0.8.0.tar.gz" --strip-components=1
mkdir build && cd build
# yaml-cpp 0.8.0 未显式设置 C++ 标准，通过 CMAKE_CXX_STANDARD=11 显式锁定
cmake .. -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_STANDARD=11 \
    -DCMAKE_INSTALL_PREFIX="${PREFIX}" \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DYAML_BUILD_SHARED_LIBS=ON \
    -DYAML_CPP_BUILD_TESTS=OFF
cmake --build . -j"${NPROC}"
cmake --install .
rm -rf "${BUILD_DIR}"

# ============================================================
# 7. brpc 1.16.0
# brpc 官方支持 C++11。coroutine_inl.h 中 if constexpr 仅在 example/test 中使用，
# BUILD_UNIT_TESTS=OFF 时不会被编译。
# ============================================================
echo ""
echo "========== [7/7] brpc 1.16.0 =========="
BUILD_DIR="/tmp/dcp-brpc-build"
rm -rf "${BUILD_DIR}" && mkdir -p "${BUILD_DIR}" && cd "${BUILD_DIR}"

tar xzf "${SRC_DIR}/brpc-1.16.0.tar.gz" --strip-components=1

cmake -S . -B build -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_CXX_STANDARD=11 \
    -DCMAKE_INSTALL_PREFIX="${PREFIX}" \
    -DCMAKE_PREFIX_PATH="${PREFIX}" \
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON \
    -DWITH_GLOG=OFF \
    -DBUILD_UNIT_TESTS=OFF \
    -DBUILD_SHARED_LIBS=ON
cmake --build build -j"${NPROC}"
cmake --install build
rm -rf "${BUILD_DIR}"

# ============================================================
# 填充 third_party/libs/${DCP_ARCH}/
# ============================================================
echo ""
echo "========== 填充 third_party 库目录 =========="
cd "${DCP_ROOT}"

copy_lib() {
    local src="$1" dest_dir="$2"
    shift 2
    mkdir -p "${dest_dir}"
    local bn; bn=$(basename "${src}")
    cp -vL "${src}" "${dest_dir}/${bn}"
    local cwd; cwd=$(pwd); cd "${dest_dir}"
    for name in "$@"; do ln -sf "${bn}" "${name}"; done
    cd "${cwd}"
}

# 查找已安装 .so 的实际文件名（版本后缀因编译环境而异，不用硬编码）
find_installed_so() {
    local dir="$1" pattern="$2"
    local found=$(find "${dir}" -maxdepth 1 -name "${pattern}" -type f -print -quit 2>/dev/null)
    if [[ -z "${found}" ]]; then
        echo "错误: 找不到 ${dir}/${pattern}" >&2
        ls "${dir}/" 2>/dev/null
        exit 1
    fi
    echo "${found}"
}

# zlib
copy_lib "$(find_installed_so "${PREFIX}/lib" "libz.so.*")" "${OUTPUT}/zlib" libz.so libz.so.1

# protobuf（真实文件名可能是 libprotobuf.so.3.21.12.0 / libprotobuf.so.32 等）
copy_lib "$(find_installed_so "${PREFIX}/lib" "libprotobuf.so.*")" "${OUTPUT}/protobuf" libprotobuf.so libprotobuf.so.32

# gflags
copy_lib "$(find_installed_so "${PREFIX}/lib" "libgflags.so.*")" "${OUTPUT}/gflag" libgflags.so libgflags.so.2.2

# openssl（openSUSE 等可能装到 lib64/ 或 lib/）
openssl_libdir="${PREFIX}/lib64"
[[ -d "${openssl_libdir}" ]] || openssl_libdir="${PREFIX}/lib"
copy_lib "$(find_installed_so "${openssl_libdir}" "libssl.so*")"   "${OUTPUT}/openssl" libssl.so
copy_lib "$(find_installed_so "${openssl_libdir}" "libcrypto.so*")" "${OUTPUT}/openssl" libcrypto.so

# leveldb
copy_lib "$(find_installed_so "${PREFIX}/lib" "libleveldb.so.*")" "${OUTPUT}/leveldb" libleveldb.so libleveldb.so.1

# yaml-cpp
copy_lib "$(find_installed_so "${PREFIX}/lib" "libyaml-cpp.so.*")" "${OUTPUT}/yaml-cpp" libyaml-cpp.so libyaml-cpp.so.0.8

# brpc
mkdir -p "${OUTPUT}/brpc"
cp -vL "$(find_installed_so "${PREFIX}/lib" "libbrpc.so*")" "${OUTPUT}/brpc/libbrpc.so"
if [[ -f "${PREFIX}/lib/libbrpc.a" ]]; then
    cp -vL "${PREFIX}/lib/libbrpc.a" "${OUTPUT}/brpc/"
fi

# protoc
cp -vL "${PREFIX}/bin/protoc" "${TOOLS_DIR}/protoc"
chmod +x "${TOOLS_DIR}/protoc"


fi  # ---- 第三方依赖编译结束 ----
# ============================================================
# 编译 DCP
# ============================================================
echo ""
echo "========== 编译 DCP =========="
# protoc 运行时需要 libprotoc.so，确保在库搜索路径中
export LD_LIBRARY_PATH="${PREFIX}/lib:${PREFIX}/lib64:${LD_LIBRARY_PATH:-}"
DCP_BUILD_DIR="${DCP_ROOT}/build/${BUILD_TYPE}"
rm -rf "${DCP_BUILD_DIR}"
cmake -S "${DCP_ROOT}" -B "${DCP_BUILD_DIR}" -G "Unix Makefiles" \
    -DCMAKE_BUILD_TYPE="${BUILD_TYPE^}" \
    -DCMAKE_C_COMPILER="${CC}" \
    -DCMAKE_CXX_COMPILER="${CXX}" \
    -DDCP_USE_THIRD_PARTY=ON \
    -DCMAKE_EXE_LINKER_FLAGS=-pthread \
    -DBUILD_TESTING=OFF
cmake --build "${DCP_BUILD_DIR}" -j"${NPROC}"

echo ""
echo "============================================"
echo "编译完成！"
echo "DCP 构建目录: ${DCP_BUILD_DIR}"
echo "依赖安装目录: ${PREFIX}"
echo ""
echo "可执行文件："
find "${DCP_BUILD_DIR}" -type f -executable -name 'dcp_*' | sort

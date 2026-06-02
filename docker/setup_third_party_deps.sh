#!/bin/bash
# setup_third_party_deps.sh — 在 Docker 构建阶段运行
# 将编译/安装的依赖库和头文件填充到 third_party/ 目录，
# 使得 CMake 可以用 DCP_USE_THIRD_PARTY=ON（默认）构建 DCP。
#
# 用法（容器内）：
#   DCP_ROOT=/workspace /path/to/setup_third_party_deps.sh
#
# 支持的架构：x86_64 / aarch64

set -eu

# ---------------------------------------------------------------------------
# 架构检测
# ---------------------------------------------------------------------------
ARCH=$(uname -m)
case "${ARCH}" in
    x86_64)  DCP_ARCH="x86_64";  ARCH_TRIPLET="x86_64-linux-gnu" ;;
    aarch64) DCP_ARCH="aarch64"; ARCH_TRIPLET="aarch64-linux-gnu" ;;
    arm64)   DCP_ARCH="aarch64"; ARCH_TRIPLET="aarch64-linux-gnu" ;;  # macOS Docker
    *) echo "ERROR: Unsupported architecture: ${ARCH}"; exit 1 ;;
esac

DCP_ROOT="${DCP_ROOT:-/workspace}"
LIBDIR="${DCP_ROOT}/third_party/libs/${DCP_ARCH}"
TOOLDIR="${DCP_ROOT}/third_party/tools/${DCP_ARCH}"
INCDIR="${DCP_ROOT}/third_party/include"
ARCH_USR_LIB="/usr/lib/${ARCH_TRIPLET}"

echo "=== 填充 third_party 依赖 (${DCP_ARCH}) ==="
echo "  LIBDIR:  ${LIBDIR}"
echo "  INCDIR:  ${INCDIR}"
echo "  TOOLDIR: ${TOOLDIR}"

mkdir -p "${LIBDIR}" "${TOOLDIR}" "${INCDIR}"

# ---------------------------------------------------------------------------
# 辅助函数：复制库文件并创建无版本号的符号链接
# ---------------------------------------------------------------------------
copy_lib() {
    local src_pattern="$1"   # 源文件路径（支持通配符）
    local dest_dir="$2"      # 目标子目录（LIBDIR 下的相对路径）
    shift 2

    # 解析通配符，取第一个匹配文件
    local resolved
    resolved=$(ls ${src_pattern} 2>/dev/null | head -1)
    if [ -z "${resolved}" ]; then
        echo "  [WARN] 未找到: ${src_pattern}，跳过"
        return
    fi

    mkdir -p "${dest_dir}"
    cp -vL "${resolved}" "${dest_dir}/"

    local bn
    bn=$(basename "${resolved}")
    (
        cd "${dest_dir}"
        for link_name in "$@"; do
            if [ ! -e "${link_name}" ]; then
                ln -sf "${bn}" "${link_name}"
                echo "  ${link_name} -> ${bn}"
            fi
        done
    )
}

# ---------------------------------------------------------------------------
# 1. OpenSSL 3.0.x（从源码编译，安装到 /usr/local/openssl）
# ---------------------------------------------------------------------------
echo "--- OpenSSL ---"
copy_lib "/usr/local/openssl/lib/libssl.so*"   "${LIBDIR}/openssl" libssl.so
copy_lib "/usr/local/openssl/lib/libcrypto.so*" "${LIBDIR}/openssl" libcrypto.so
cp -r /usr/local/openssl/include/openssl "${INCDIR}/"

# ---------------------------------------------------------------------------
# 2. brpc 1.16.0（从源码编译，安装到 /usr/local）
# ---------------------------------------------------------------------------
echo "--- brpc ---"
copy_lib "/usr/local/lib/libbrpc.so" "${LIBDIR}/brpc"
# brpc 头文件需要 third_party/include/brpc/brpc/server.h 这样的嵌套布局
mkdir -p "${INCDIR}/brpc"
cp -r /usr/local/include/brpc "${INCDIR}/brpc/"

# ---------------------------------------------------------------------------
# 3. Protobuf 3.21.x（从源码编译，安装到 /usr/local）
# ---------------------------------------------------------------------------
echo "--- Protobuf ---"
copy_lib '/usr/local/lib/libprotobuf.so*' "${LIBDIR}/protobuf" libprotobuf.so
# protobuf 头文件在 google/protobuf/ 下
cp -r /usr/local/include/google "${INCDIR}/"

# ---------------------------------------------------------------------------
# 4. yaml-cpp 0.8.0（从源码编译，安装到 /usr/local）
# ---------------------------------------------------------------------------
echo "--- yaml-cpp ---"
copy_lib "/usr/local/lib/libyaml-cpp.so*" "${LIBDIR}/yaml-cpp" libyaml-cpp.so
cp -r /usr/local/include/yaml-cpp "${INCDIR}/"

# ---------------------------------------------------------------------------
# 5. gflags（apt 安装）
# ---------------------------------------------------------------------------
echo "--- gflags ---"
copy_lib "${ARCH_USR_LIB}/libgflags.so*" "${LIBDIR}/gflag" libgflags.so
# 注意：apt 安装的目录名是 gflags（带 's'），CMake 的 include_hint 是 "gflag"
cp -r /usr/include/gflags "${INCDIR}/gflag"

# ---------------------------------------------------------------------------
# 6. leveldb（apt 安装）
# ---------------------------------------------------------------------------
echo "--- leveldb ---"
copy_lib "${ARCH_USR_LIB}/libleveldb.so*" "${LIBDIR}/leveldb" libleveldb.so
cp -r /usr/include/leveldb "${INCDIR}/"

# ---------------------------------------------------------------------------
# 7. zlib（apt 安装）
# ---------------------------------------------------------------------------
echo "--- zlib ---"
copy_lib "${ARCH_USR_LIB}/libz.so*" "${LIBDIR}/zlib" libz.so
# zlib 头文件只有 zlib.h / zconf.h，需要放入 zlib 子目录
mkdir -p "${INCDIR}/zlib"
cp /usr/include/zlib.h /usr/include/zconf.h "${INCDIR}/zlib/" 2>/dev/null || true

# ---------------------------------------------------------------------------
# 8. protoc
# ---------------------------------------------------------------------------
echo "--- protoc ---"
if [ -x /usr/local/bin/protoc ]; then
    cp -v /usr/local/bin/protoc "${TOOLDIR}/protoc"
elif [ -x /usr/bin/protoc ]; then
    cp -v /usr/bin/protoc "${TOOLDIR}/protoc"
else
    echo "ERROR: protoc 未找到！"
    exit 1
fi
chmod +x "${TOOLDIR}/protoc"

# ---------------------------------------------------------------------------
# 9. 验证关键文件
# ---------------------------------------------------------------------------
echo ""
echo "=== 验证 third_party 结构 ==="
check_file() {
    if [ -e "$1" ]; then
        echo "  [OK] $1"
    else
        echo "  [MISSING] $1"
    fi
}

check_file "${LIBDIR}/brpc/libbrpc.so"
check_file "${LIBDIR}/openssl/libssl.so"
check_file "${LIBDIR}/openssl/libcrypto.so"
check_file "${LIBDIR}/protobuf/libprotobuf.so"
check_file "${LIBDIR}/yaml-cpp/libyaml-cpp.so"
check_file "${LIBDIR}/gflag/libgflags.so"
check_file "${LIBDIR}/leveldb/libleveldb.so"
check_file "${LIBDIR}/zlib/libz.so"
check_file "${TOOLDIR}/protoc"
check_file "${INCDIR}/brpc/brpc/server.h"
check_file "${INCDIR}/google/protobuf/stubs/common.h"
check_file "${INCDIR}/openssl/ssl.h"
check_file "${INCDIR}/yaml-cpp/yaml.h"
check_file "${INCDIR}/gflag/gflags.h"
check_file "${INCDIR}/leveldb/db.h"
check_file "${INCDIR}/zlib/zlib.h"

echo ""
echo "=== 填充完成 ==="

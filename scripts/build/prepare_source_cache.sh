#!/usr/bin/env bash
# =============================================================================
# DCP Conan 源码缓存准备脚本（x86_64 联网机用）
# =============================================================================
# 功能：
#   1. 导出 brpc 自建 recipe 到 Conan cache
#   2. conan install --build='*' 下载全部依赖源码 + 编译（触发 source tarball 下载）
#   3. conan cache save '*' 打包全量缓存（recipe + source + binary）
#   4. 生成 sha256 校验和
#
# 用法：
#   ./scripts/build/prepare_source_cache.sh                    # 默认 Release + amd64
#   ./scripts/build/prepare_source_cache.sh debug amd64        # Debug + amd64
#   ./scripts/build/prepare_source_cache.sh release aarch64   # Release + aarch64（需真机）
#
# 环境要求：
#   - Conan 2.x 已安装
#   - Internet 可访问 ConanCenter
#   - aarch64 模式需在真实 aarch64 机器上运行（QEMU 模拟产物 package_id 不匹配）
# =============================================================================

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
MODE="${1:-release}"
DCP_ARCH="${2:-amd64}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"

# ------------------------------------------------------------------
# 参数校验
# ------------------------------------------------------------------
case "${MODE}" in
    debug)   BUILD_TYPE="Debug" ;;
    release) BUILD_TYPE="Release" ;;
    *)
        echo "错误: 无效的构建模式 '${MODE}'，可选: debug | release"
        exit 1
        ;;
esac

case "${DCP_ARCH}" in
    amd64)   CONAN_PROFILE="conan/profiles/amd64" ;;
    aarch64) CONAN_PROFILE="conan/profiles/aarch64" ;;
    *)
        echo "错误: 无效的架构 '${DCP_ARCH}'，可选: amd64 | aarch64"
        exit 1
        ;;
esac

# ------------------------------------------------------------------
# 读取 DCP 版本号（用于 cache 文件命名）
# ------------------------------------------------------------------
DCP_VERSION="$(grep -E '^\s*version\s*=' "${ROOT_DIR}/conanfile.py" | head -1 | sed 's/.*"\(.*\)".*/\1/')"
if [[ -z "${DCP_VERSION}" ]]; then
    echo "错误: 无法从 conanfile.py 读取 version"
    exit 1
fi

CACHE_DIR="${ROOT_DIR}/.cache/source"
mkdir -p "${CACHE_DIR}"
CACHE_FILE="${CACHE_DIR}/dcp_source_cache_v${DCP_VERSION}_${DCP_ARCH}_${MODE}.tgz"
BUILD_DIR="${ROOT_DIR}/build/cache-prep"

echo "=== DCP Conan 源码缓存准备 ==="
echo "  版本:     ${DCP_VERSION}"
echo "  架构:     ${DCP_ARCH}"
echo "  构建类型: ${BUILD_TYPE}"
echo "  产物:     ${CACHE_FILE}"
echo ""

# ------------------------------------------------------------------
# Step 1: 导出 brpc recipe
# ------------------------------------------------------------------
echo "--- Step 1: 导出 brpc recipe ---"
conan export "${ROOT_DIR}/conan/recipes/brpc/all" --version=1.17.0
echo ""

# ------------------------------------------------------------------
# Step 2: 全量 conan install（下载 source + 编译）
# ------------------------------------------------------------------
echo "--- Step 2: conan install --build='*'（下载源码 + 编译，约 10-15 分钟）---"
conan install "${ROOT_DIR}" \
    -of="${BUILD_DIR}" \
    -s "build_type=${BUILD_TYPE}" \
    -pr=default \
    -pr="${ROOT_DIR}/${CONAN_PROFILE}" \
    --build='*'

echo ""
echo "=== 编译完成 ==="

# ------------------------------------------------------------------
# Step 3: 打包全量缓存
# ------------------------------------------------------------------
echo ""
echo "--- Step 3: conan cache save ---"
conan cache save '*' --file="${CACHE_FILE}"

echo ""
echo "=== 缓存打包完成 ==="
ls -lh "${CACHE_FILE}"

# ------------------------------------------------------------------
# Step 4: 生成校验和
# ------------------------------------------------------------------
echo ""
echo "--- Step 4: 生成 sha256 ---"
sha256sum "${CACHE_FILE}" > "${CACHE_FILE}.sha256"
cat "${CACHE_FILE}.sha256"

# ------------------------------------------------------------------
# Step 5: 清理
# ------------------------------------------------------------------
echo ""
echo "--- Step 5: 清理临时构建目录 ---"
rm -rf "${BUILD_DIR}"

echo ""
echo "=== 完成 ==="
echo ""
echo "  将以下文件传输到离线环境："
echo "    ${CACHE_FILE}"
echo "    ${CACHE_FILE}.sha256"
echo ""
echo "  离线机执行："
echo "    sha256sum -c ${CACHE_FILE}.sha256"
echo "    conan cache restore ${CACHE_FILE}"
echo "    ./scripts/build.sh ${MODE}"

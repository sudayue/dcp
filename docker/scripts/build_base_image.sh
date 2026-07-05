#!/bin/bash
# 构建 DCP 构建基础镜像（Conan 版）并导出为 tar.gz
#
# 此镜像固化编译工具链 + Conan 2 预编译依赖缓存（/root/.conan2），
# 作为 Dockerfile.standalone / Dockerfile.plugin-base 的 builder 阶段基础镜像。
# 首次构建需联网（Conan 从 ConanCenter 拉取并编译依赖）；导出后离线环境 docker load 复用，
# 后续 DCP 源码构建不再联网、不重新编译依赖。
#
# 用法:
#   ./docker/build_base_image.sh              # 默认构建 + 导出
#   ./docker/build_base_image.sh --no-cache   # 全量重新构建
#
# 输出（docker/images/ 目录下）:
#   dcp-build-base-20.04-amd64.tar.gz          # x86_64
#   dcp-build-base-20.04-arm64.tar.gz          # arm64

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

# ---------------------------------------------------------------------------
# 参数解析
# ---------------------------------------------------------------------------
# 架构检测在 TAG 赋值之前完成
# 注意：镜像 tag 用 PKG_ARCH（amd64/arm64），但 Conan cache 文件名用 ARCH_TOKEN
# （amd64/aarch64，与 prepare_source_cache.sh 命名一致）。两者不同，勿混用。
ARCH="$(uname -m)"
case "${ARCH}" in
    x86_64)       PKG_ARCH="amd64";  ARCH_TOKEN="amd64" ;;
    aarch64|arm64) PKG_ARCH="arm64"; ARCH_TOKEN="aarch64" ;;
    *)
        echo "❌ 不支持的架构: ${ARCH}"
        exit 1
        ;;
esac

OUTPUT="${PROJECT_DIR}/docker/images/dcp-build-base-20.04-${PKG_ARCH}.tar.gz"
TAG="dcp-build-base:20.04-${PKG_ARCH}"
CACHE_ARG=""

while [[ $# -gt 0 ]]; do
    case "$1" in
        --tag)
            TAG="$2"
            shift 2
            ;;
        --no-cache)
            CACHE_ARG="--no-cache"
            shift
            ;;
        -h|--help)
            sed -n '2,16p' "$0" | sed 's/^# //'
            exit 0
            ;;
        *)
            echo "未知参数: $1"
            exit 1
            ;;
    esac
done

echo "=== DCP 构建基础镜像 ==="
echo "  镜像标签: ${TAG}"
echo "  输出文件: dcp-build-base-20.04-${PKG_ARCH}.tar.gz"
echo "  架构:     ${ARCH} (${PKG_ARCH})"
echo ""

# ---------------------------------------------------------------------------
# 基础镜像检查
# ---------------------------------------------------------------------------
if ! docker image inspect ubuntu:20.04 &>/dev/null; then
    BASE_TB="${PROJECT_DIR}/docker/images/ubuntu-20.04-${PKG_ARCH}.tar.gz"
    if [[ -f "${BASE_TB}" ]]; then
        echo "--- 离线加载 ubuntu:20.04 ---"
        gunzip -c "${BASE_TB}" | docker load
    else
        echo "⏳ 拉取 ubuntu:20.04（需要网络）..."
        docker pull ubuntu:20.04
    fi
fi

# ---------------------------------------------------------------------------
# 验证构建材料
# ---------------------------------------------------------------------------
echo "--- 验证构建材料 ---"
REQUIRED=(
    "docker/Dockerfile.build-base"
    "conanfile.py"
    "conan/profiles/amd64"
    "conan/profiles/aarch64"
    "conan/recipes/brpc/all/conanfile.py"
)
for f in "${REQUIRED[@]}"; do
    if [[ -f "${PROJECT_DIR}/${f}" ]]; then
        echo "  [OK] ${f}"
    else
        echo "  [MISSING] ${f}"
        exit 1
    fi
done
echo ""

# ---------------------------------------------------------------------------
# 准备 Conan 源码缓存 tarball（Dockerfile.build-base 通过 COPY ${CACHE_FILE} 恢复）
# ---------------------------------------------------------------------------
# cache 文件名与 prepare_source_cache.sh 一致：dcp_source_cache_v<ver>_<ARCH_TOKEN>_release.tgz
# ARCH_TOKEN 用 amd64/aarch64（注意不是镜像 tag 的 arm64）。
DCP_VERSION="$(grep -E '^\s*version\s*=' "${PROJECT_DIR}/conanfile.py" | head -1 | sed 's/.*"\(.*\)".*/\1/')"
if [[ -z "${DCP_VERSION}" ]]; then
    echo "❌ 无法从 conanfile.py 读取 version" >&2
    exit 1
fi
CACHE_FILE_NAME="dcp_source_cache_v${DCP_VERSION}_${ARCH_TOKEN}_release.tgz"
CACHE_FILE_PATH="${PROJECT_DIR}/${CACHE_FILE_NAME}"

if [[ -f "${CACHE_FILE_PATH}" ]]; then
    echo "--- 复用已有 Conan 缓存: ${CACHE_FILE_NAME} ---"
else
    echo "--- 未找到 ${CACHE_FILE_NAME}，在宿主机联网生成（prepare_source_cache.sh，约 10-15 分钟）---"
    # 在宿主机联网下载 + 编译 Conan 依赖并打包 cache，规避容器内 ConanCenter/github 超时
    "${PROJECT_DIR}/scripts/build/prepare_source_cache.sh" release "${ARCH_TOKEN}"
    if [[ ! -f "${CACHE_FILE_PATH}" ]]; then
        echo "❌ prepare_source_cache.sh 未生成 ${CACHE_FILE_PATH}" >&2
        exit 1
    fi
fi
echo ""

# ---------------------------------------------------------------------------
# 构建
# ---------------------------------------------------------------------------
echo "--- 构建镜像 ---"
cd "${PROJECT_DIR}"
docker build \
    ${CACHE_ARG} \
    --build-arg "CACHE_FILE=${CACHE_FILE_NAME}" \
    -t "${TAG}" \
    -f docker/Dockerfile.build-base \
    .

echo ""
echo "=== 镜像已构建 ==="
docker images "${TAG}"

# ---------------------------------------------------------------------------
# 导出
# ---------------------------------------------------------------------------
echo ""
echo "--- 导出 tar.gz ---"
docker save "${TAG}" | gzip > "${OUTPUT}"
echo "  ${OUTPUT}"
echo "  大小: $(du -h "${OUTPUT}" | cut -f1)"

echo ""
echo "=== 完成 ==="
echo "离线机器上加载: gunzip -c dcp-build-base-20.04-${PKG_ARCH}.tar.gz | docker load"

# 清理宿主机临时 cache tarball（已固化进镜像，避免污染工作区）
if [[ -f "${CACHE_FILE_PATH}" ]]; then
    rm -f "${CACHE_FILE_PATH}" "${CACHE_FILE_PATH}.sha256"
fi

#!/bin/bash
# DCP Standalone Docker 镜像打包脚本
# 将构建好的镜像、配置、Compose 文件打包为可分发的 tar.gz
#
# 用法:
#   ./docker/package.sh [选项]
#
# 选项:
#   --tag TAG       要导出的镜像标签（默认: dcp-standalone:latest）
#   --output NAME   输出包名（默认: dcp-standalone-docker-<version>-<arch>.tar.gz）
#   --with-config   将 config/dcp.yaml 也打包进去
#
# 示例:
#   ./docker/package.sh                                    # 默认打包
#   ./docker/package.sh --tag dcp-standalone:v1            # 指定镜像
#   ./docker/package.sh --output dcp-standalone-arm64.tar.gz

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

# ---------------------------------------------------------------------------
# 参数解析
# ---------------------------------------------------------------------------
TAG="dcp-standalone:latest"
OUTPUT=""
WITH_CONFIG=false

while [[ $# -gt 0 ]]; do
    case "$1" in
        --tag)
            TAG="$2"
            shift 2
            ;;
        --output)
            OUTPUT="$2"
            shift 2
            ;;
        --with-config)
            WITH_CONFIG=true
            shift
            ;;
        -h|--help)
            head -22 "$0" | grep '^#' | sed 's/^# \?//'
            exit 0
            ;;
        *)
            echo "未知参数: $1"
            exit 1
            ;;
    esac
done

# ---------------------------------------------------------------------------
# 确定输出文件名
# ---------------------------------------------------------------------------
ARCH="$(uname -m)"
case "${ARCH}" in
    x86_64)   PKG_ARCH="amd64" ;;
    aarch64)  PKG_ARCH="arm64" ;;
    arm64)    PKG_ARCH="arm64" ;;
    *)        PKG_ARCH="${ARCH}" ;;
esac

VERSION="$(cat "${PROJECT_DIR}/VERSION" 2>/dev/null || echo 'dev')"

if [[ -z "${OUTPUT}" ]]; then
    OUTPUT="dcp-standalone-docker-${VERSION}-${PKG_ARCH}.tar.gz"
fi

# 输出到 build/dist/ 目录
DIST_DIR="${PROJECT_DIR}/build/dist"
mkdir -p "${DIST_DIR}"
OUTPUT_PATH="${DIST_DIR}/${OUTPUT}"

# ---------------------------------------------------------------------------
# 验证镜像存在
# ---------------------------------------------------------------------------
if ! docker image inspect "${TAG}" &>/dev/null; then
    echo "❌ 镜像 ${TAG} 不存在"
    echo "   请先运行: ./docker/scripts/build.sh --tag ${TAG}"
    exit 1
fi

echo "=== DCP Standalone Docker 打包 ==="
echo "  镜像:   ${TAG}"
echo "  输出:   ${OUTPUT_PATH}"
echo "  架构:   ${PKG_ARCH}"
echo ""

# ---------------------------------------------------------------------------
# 创建临时打包目录
# ---------------------------------------------------------------------------
STAGE_DIR="$(mktemp -d)"
PACKAGE_NAME="$(basename "${OUTPUT}" .tar.gz)"
STAGE_PKG="${STAGE_DIR}/${PACKAGE_NAME}"
mkdir -p "${STAGE_PKG}"

echo "--- 导出 Docker 镜像 ---"
docker save "${TAG}" | gzip > "${STAGE_PKG}/dcp-standalone.tar.gz"
echo "  镜像已导出: dcp-standalone.tar.gz ($(du -h "${STAGE_PKG}/dcp-standalone.tar.gz" | cut -f1))"

echo "--- 复制部署文件 ---"
cp "${PROJECT_DIR}/docker/docker-compose.standalone.yml" "${STAGE_PKG}/"
echo "  docker-compose.standalone.yml"

if [[ "${WITH_CONFIG}" == "true" ]]; then
    cp "${PROJECT_DIR}/config/dcp.yaml" "${STAGE_PKG}/dcp.yaml"
    echo "  dcp.yaml"
fi

# 复制安装说明
cp "${SCRIPT_DIR}/../INSTALL.txt" "${STAGE_PKG}/INSTALL.txt"
echo "  INSTALL.txt"

# 复制安装脚本（来自 docker/install.sh）
cp "${SCRIPT_DIR}/install.sh" "${STAGE_PKG}/install.sh"
chmod +x "${STAGE_PKG}/install.sh"
echo "  install.sh"

# 创建 plugin_zips 目录（运维人员放入 ZIP 插件包）
mkdir -p "${STAGE_PKG}/plugin_zips"
echo "  plugin_zips/"

# ---------------------------------------------------------------------------
# 打包
# ---------------------------------------------------------------------------
echo ""
echo "--- 压缩打包 ---"
tar -czf "${OUTPUT_PATH}" -C "${STAGE_DIR}" "${PACKAGE_NAME}"
rm -rf "${STAGE_DIR}"

echo ""
echo "=== 打包完成 ==="
echo "  文件: ${OUTPUT_PATH}"
echo "  大小: $(du -h "${OUTPUT_PATH}" | cut -f1)"
echo ""
echo "包含文件:"
tar tzf "${OUTPUT_PATH}" | sed 's/^/  /'
echo ""
echo "分发到目标机器后执行:"
echo "  tar xzf ${OUTPUT} && cd ${PACKAGE_NAME} && ./install.sh"

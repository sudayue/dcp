#!/bin/bash
# =============================================================================
# DCP 多插件 Docker 镜像构建脚本
# =============================================================================
# 扫描构建产物目录，为每个插件构建独立 Docker 镜像，并生成 docker-compose.yml。
#
# 用法：
#   ./docker/build-all.sh [debug|release] [--tag-prefix PREFIX] [--registry PATH]
#
# 示例：
#   ./docker/build-all.sh release
#   ./docker/build-all.sh debug --tag-prefix myrepo/
#   ./docker/build-all.sh release --registry config/plugin-registry.yaml
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

# 默认参数
BUILD_MODE="${1:-release}"
TAG_PREFIX="${TAG_PREFIX:-dcp-}"
REGISTRY_FILE=""
MASTER_ONLY=false

# 解析参数
shift 2>/dev/null || true
while [[ $# -gt 0 ]]; do
    case "$1" in
        --tag-prefix)
            TAG_PREFIX="$2"
            shift 2
            ;;
        --registry)
            REGISTRY_FILE="$2"
            shift 2
            ;;
        --master-only)
            MASTER_ONLY=true
            shift
            ;;
        *)
            echo "未知参数: $1"
            exit 1
            ;;
    esac
done

BUILD_DIR="${PROJECT_DIR}/build/${BUILD_MODE}"
PLUGINS_DIR="${BUILD_DIR}/plugins"

if [ ! -d "${BUILD_DIR}" ]; then
    echo "❌ 构建目录不存在: ${BUILD_DIR}"
    echo "   请先执行: ./bin/build.sh ${BUILD_MODE}"
    exit 1
fi

# 读取版本号
VERSION=$(cat "${PROJECT_DIR}/VERSION" 2>/dev/null || echo "1.0.0")
ARCH=$(uname -m | sed 's/x86_64/amd64/' | sed 's/aarch64/arm64/')

echo "=== DCP 多插件 Docker 镜像构建 ==="
echo "  构建模式: ${BUILD_MODE}"
echo "  版本:     ${VERSION}"
echo "  架构:     ${ARCH}"
echo "  标签前缀: ${TAG_PREFIX}"
echo ""

# ------------------------------------------------------------------
# 构建基础 Master 镜像（dcp_standalone）
# ------------------------------------------------------------------
MASTER_IMAGE="${TAG_PREFIX}master:${VERSION}-${ARCH}"
echo "[1/2] 构建 Master 镜像: ${MASTER_IMAGE}"

docker build \
    -f "${SCRIPT_DIR}/Dockerfile.standalone" \
    -t "${MASTER_IMAGE}" \
    "${PROJECT_DIR}"

echo "  ✅ Master 镜像已构建: ${MASTER_IMAGE}"
echo ""

if [ "${MASTER_ONLY}" == "true" ]; then
    echo "=== 完成（仅 Master 镜像）==="
    exit 0
fi

# ------------------------------------------------------------------
# 发现插件并构建镜像
# ------------------------------------------------------------------
if [ ! -d "${PLUGINS_DIR}" ]; then
    echo "⚠ 插件目录不存在: ${PLUGINS_DIR}"
    echo "  仅构建了 Master 镜像，跳过插件镜像。"
    exit 0
fi

# 重置 / 创建 plugin-registry.yaml
REGISTRY_PATH="${REGISTRY_FILE:-${PROJECT_DIR}/config/plugin-registry.yaml}"
mkdir -p "$(dirname "${REGISTRY_PATH}")"

echo "# DCP Plugin Registry — 由 build-all.sh 自动生成" > "${REGISTRY_PATH}"
echo "# 生成时间: $(date)" >> "${REGISTRY_PATH}"
echo "" >> "${REGISTRY_PATH}"
echo "plugins:" >> "${REGISTRY_PATH}"

PLUGIN_COUNT=0
BASE_PORT=8721

echo "[2/2] 构建插件镜像..."

for plugin_dir in "${PLUGINS_DIR}"/*/; do
    PLUGIN_ID=$(basename "${plugin_dir}")

    # 跳过非插件目录
    if [ ! -f "${plugin_dir}/plugin.yaml" ]; then
        continue
    fi

    # 从 plugin.yaml 读取 library 字段判断是否为 library 模式插件
    LIB_FIELD=$(grep '^library:' "${plugin_dir}/plugin.yaml" 2>/dev/null | sed 's/^library:[[:space:]]*//' | tr -d '"' || true)
    if [ -z "${LIB_FIELD}" ]; then
        echo "  ⏭ 跳过 ${PLUGIN_ID}（无 library 字段，非 dlopen 模式插件）"
        continue
    fi

    PORT=$((BASE_PORT + PLUGIN_COUNT))
    PLUGIN_IMAGE="${TAG_PREFIX}plugin-${PLUGIN_ID}:${VERSION}-${ARCH}"

    echo "  构建插件镜像: ${PLUGIN_IMAGE} (port=${PORT})"

    docker build \
        -f "${SCRIPT_DIR}/Dockerfile.plugin" \
        --build-arg "PLUGIN_ID=${PLUGIN_ID}" \
        --build-arg "PLUGIN_PORT=${PORT}" \
        -t "${PLUGIN_IMAGE}" \
        "${BUILD_DIR}"

    echo "  ✅ ${PLUGIN_IMAGE}"

    # 写入 registry
    cat >> "${REGISTRY_PATH}" << EOF
  - plugin_id: ${PLUGIN_ID}
    endpoint: plugin-${PLUGIN_ID}:${PORT}
EOF

    PLUGIN_COUNT=$((PLUGIN_COUNT + 1))
done

echo ""
echo "=== 构建完成 ==="
echo "  插件镜像: ${PLUGIN_COUNT} 个"
echo "  Registry: ${REGISTRY_PATH}"
echo ""
echo "镜像列表:"
echo "  ${MASTER_IMAGE}"
docker images --format '  {{.Repository}}:{{.Tag}}' | grep "${TAG_PREFIX}" || true
echo ""
echo "下一步:"
echo "  docker-compose -f docker/docker-compose.multi.yml up -d"

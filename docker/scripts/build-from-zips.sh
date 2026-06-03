#!/bin/bash
# =============================================================================
# DCP 插件容器批量构建 + docker-compose 生成
# =============================================================================
# 扫描 ./plugin_zips/*.zip，每个 ZIP 构建独立镜像，自动生成 docker-compose.yml。
#
# 用法：
#   ./docker/build-from-zips.sh [debug|release]
#
# 产出：
#   docker-compose.yml          ← 自动生成（Master + N 个插件 service）
#   dcp-model-<model_id>.tar    ← 每个插件的 Docker 镜像
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

BUILD_MODE="${1:-release}"
ZIP_DIR="${PROJECT_DIR}/plugin_zips"
OUTPUT_COMPOSE="${PROJECT_DIR}/docker-compose.yml"

if [ ! -d "${ZIP_DIR}" ]; then
    echo "❌ ZIP 目录不存在: ${ZIP_DIR}"
    echo "   请创建该目录并放入 .zip 插件包"
    exit 1
fi

# 检查是否有 ZIP 文件
ZIP_COUNT=$(find "${ZIP_DIR}" -maxdepth 1 -name "*.zip" -o -name "*.ZIP" | wc -l)
if [ "${ZIP_COUNT}" -eq 0 ]; then
    echo "❌ ${ZIP_DIR} 中没有 .zip 文件"
    exit 1
fi

VERSION=$(cat "${PROJECT_DIR}/VERSION" 2>/dev/null || echo "1.0.0")
ARCH=$(uname -m | sed 's/x86_64/amd64/' | sed 's/aarch64/arm64/')
# third_party 目录用的架构名（x86_64 / aarch64）
TARGET_ARCH=$(uname -m | sed 's/x86_64/x86_64/' | sed 's/aarch64/aarch64/')

echo "=== DCP 插件容器构建 ==="
echo "  ZIP 目录: ${ZIP_DIR}"
echo "  ZIP 数量: ${ZIP_COUNT}"
echo "  构建模式: ${BUILD_MODE}"
echo ""

# ------------------------------------------------------------------
# 生成 docker-compose.yml 头部
# ------------------------------------------------------------------
MASTER_IMAGE="dcp-master:${VERSION}-${ARCH}"

cat > "${OUTPUT_COMPOSE}" << HEADER
# =============================================================================
# DCP 多插件部署配置 — 由 build-from-zips.sh 自动生成
# =============================================================================
version: "3.8"

services:
  master:
    image: ${MASTER_IMAGE}
    pull_policy: never
    container_name: dcp-master
    network_mode: host
    volumes:
      - ./config/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro
      - dcp-logs:/opt/dcp/logs
      - /etc/localtime:/etc/localtime:ro
    restart: unless-stopped

HEADER

# ------------------------------------------------------------------
# 遍历 ZIP，构建镜像并生成 service 定义
# ------------------------------------------------------------------
BASE_PORT=8721
INDEX=0

for ZIP_FILE in "${ZIP_DIR}"/*.zip "${ZIP_DIR}"/*.ZIP; do
    [ -f "${ZIP_FILE}" ] || continue

    ZIP_NAME=$(basename "${ZIP_FILE}" .zip)
    ZIP_NAME=$(basename "${ZIP_NAME}" .ZIP)

    echo "[$((INDEX + 1))/${ZIP_COUNT}] 处理: ${ZIP_NAME}.zip"

    # 读取 model_info.json（完整内容，用于 SHA256 计算）
    MODEL_JSON=$(unzip -p "${ZIP_FILE}" '*/model_info.json' 'model_info.json' 2>/dev/null || true)
    if [ -z "${MODEL_JSON}" ]; then
        echo "  ⚠ 未找到 model_info.json，跳过"
        continue
    fi

    # 计算 model_id = SHA256[:12]
    MODEL_ID=$(echo -n "${MODEL_JSON}" | sha256sum | awk '{print substr($1,1,12)}')
    MODEL_NAME=$(echo "${MODEL_JSON}" | python3 -c "import sys,json; print(json.load(sys.stdin).get('name',''))" 2>/dev/null || echo "${ZIP_NAME}")

    PORT=$((BASE_PORT + INDEX))
    IMAGE="dcp-model-${MODEL_ID}:${VERSION}-${ARCH}"

    echo "  model_id: ${MODEL_ID}"
    echo "  name:     ${MODEL_NAME}"
    echo "  port:     ${PORT}"
    echo "  image:    ${IMAGE}"

    # 复制 ZIP 到项目内临时目录（Docker 只能 COPY build context 内的文件）
    mkdir -p "${PROJECT_DIR}/.tmp"
    cp "${ZIP_FILE}" "${PROJECT_DIR}/.tmp/${MODEL_ID}.zip"

    # 检测插件是否有源码（有 CMakeLists.txt 则从源码编译，否则仅用 ZIP 中 .so）
    if [ -f "${PROJECT_DIR}/plugins/${ZIP_NAME}/CMakeLists.txt" ]; then
        PLUGIN_SRC_ARG="--build-arg PLUGIN_DIRECTORIES=plugins/${ZIP_NAME}"
    else
        PLUGIN_SRC_ARG=""
    fi

    # 构建 Docker 镜像（多阶段构建，Stage 1 编译 dcp_PluginHost，可选编译插件 .so）
    docker build \
        -f "${SCRIPT_DIR}/../Dockerfile.plugin" \
        --build-arg "BUILD_BASE=dcp-build-base:20.04-${ARCH}" \
        --build-arg "ZIP_FILE=.tmp/${MODEL_ID}.zip" \
        --build-arg "PLUGIN_PORT=${PORT}" \
        ${PLUGIN_SRC_ARG} \
        -t "${IMAGE}" \
        "${PROJECT_DIR}" 2>&1

    rm -f "${PROJECT_DIR}/.tmp/${MODEL_ID}.zip"

    # 写入 compose service 定义
    cat >> "${OUTPUT_COMPOSE}" << SERVICE
  model-${MODEL_ID}:
    image: ${IMAGE}
    pull_policy: never
    container_name: model-${MODEL_ID}
    network_mode: host
    environment:
      DCP_PLUGIN_PORT: "${PORT}"
      WORKER_ENDPOINT: 127.0.0.1:8710
    restart: unless-stopped

SERVICE

    INDEX=$((INDEX + 1))
    echo ""
done

# ------------------------------------------------------------------
# 生成 volumes 定义
# ------------------------------------------------------------------
cat >> "${OUTPUT_COMPOSE}" << 'FOOTER'
volumes:
  dcp-logs:
FOOTER

echo "=== 完成 ==="
echo "  插件镜像: ${INDEX} 个"
echo "  Compose:  ${OUTPUT_COMPOSE}"
echo ""
echo "启动: docker-compose up -d"

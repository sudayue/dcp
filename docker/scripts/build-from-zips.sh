#!/bin/bash
# =============================================================================
# DCP 插件容器批量构建 + docker-compose 生成
# =============================================================================
# 扫描 ./runtime/plugin_zips/*.zip，构建共享基础镜像（仅一次），然后为每个 ZIP 构建薄镜像，
# 自动生成 docker-compose.yml。
#
# 用法：
#   ./docker/build-from-zips.sh [debug|release]
#
# 产出：
#   dcp-plugin-base:<ver>-<arch>   ← 共享运行时基础镜像（仅一次编译）
#   docker-compose.yml             ← 自动生成（Master + N 个插件 service）
#   dcp-model-<package_digest>.tar ← 每个插件的 Docker 镜像
# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

BUILD_MODE="${1:-release}"
ZIP_DIR="${PROJECT_DIR}/runtime/plugin_zips"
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

echo "=== DCP 插件容器构建 ==="
echo "  ZIP 目录: ${ZIP_DIR}"
echo "  ZIP 数量: ${ZIP_COUNT}"
echo "  构建模式: ${BUILD_MODE}"
echo ""

# ==========================================================================
# Step 1: 构建共享运行时基础镜像（仅一次）
# ==========================================================================
# 基础镜像包含所有插件共用的 dcp_plugin_host、dcp_model_host、
# 运行时 .so 依赖（brpc、protobuf、ssl 等），编译一次即可。
PLUGIN_BASE_IMAGE="dcp-plugin-base:${VERSION}-${ARCH}"

echo "=== Step 1/2: 构建共享运行时基础镜像（仅一次） ==="
if ! docker build \
    --pull=false \
    --platform "linux/${ARCH}" \
    -f "${SCRIPT_DIR}/../Dockerfile.plugin-base" \
    --build-arg "BUILD_BASE=dcp-build-base:20.04-${ARCH}" \
    -t "${PLUGIN_BASE_IMAGE}" \
    "${PROJECT_DIR}"; then
    echo "❌ 基础镜像构建失败"
    exit 1
fi

echo ""
echo "  基础镜像: ${PLUGIN_BASE_IMAGE}"
echo ""

# ==========================================================================
# Step 2: 遍历 ZIP，宿主机解压 + 构建薄镜像 + 生成 compose
# ==========================================================================

# 生成 docker-compose.yml 头部
MASTER_IMAGE="dcp-standalone:latest-${ARCH}"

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
      - ./config:/opt/dcp/conf:ro
      - dcp-logs:/opt/dcp/logs
      - /etc/localtime:/etc/localtime:ro
    restart: unless-stopped

HEADER

BASE_PORT=8721
INDEX=0
TMP_DIR="${PROJECT_DIR}/.tmp"

for ZIP_FILE in "${ZIP_DIR}"/*.zip "${ZIP_DIR}"/*.ZIP; do
    [ -f "${ZIP_FILE}" ] || continue

    ZIP_NAME=$(basename "${ZIP_FILE}" .zip)
    ZIP_NAME=$(basename "${ZIP_NAME}" .ZIP)

    echo "[$((INDEX + 1))/${ZIP_COUNT}] 处理: ${ZIP_NAME}.zip"

    # 读取 model_info.json（完整内容，用于 SHA256 计算）
    MODEL_JSON=$(unzip -p "${ZIP_FILE}" '*/model_info.json' 'model_info.json' || true)
    if [ -z "${MODEL_JSON}" ]; then
        echo "  ❌ 未找到 model_info.json"
        exit 1
    fi

    # 计算包内容摘要，仅用于构建临时目录，不作为 plugin_id 或 route_key。
    PACKAGE_DIGEST=$(echo -n "${MODEL_JSON}" | sha256sum | awk '{print substr($1,1,12)}')

    # 从 model_info.json 提取镜像名（name 字段）和版本（version 字段）
    RAW_NAME=$(echo "${MODEL_JSON}" | python3 -c "import sys,json; print(json.load(sys.stdin).get('name',''))") || true
    if [ -z "${RAW_NAME}" ]; then
        echo "  ❌ model_info.json 中缺少 'name' 字段（JSON 解析失败或字段缺失）"
        exit 1
    fi
    RAW_VERSION=$(echo "${MODEL_JSON}" | python3 -c "import sys,json; d=json.load(sys.stdin); print(d.get('version',d.get('model_version','1.0')))") || true
    if [ -z "${RAW_VERSION}" ]; then
        echo "  ❌ model_info.json 中缺少 'version' 或 'model_version' 字段（JSON 解析失败或字段缺失）"
        exit 1
    fi

    # 标准化名称：小写，下划线/空格 → 连字符
    IMG_NAME=$(echo "${RAW_NAME}" | tr '[:upper:]' '[:lower:]' | tr '_ ' '-' | sed 's/[^a-z0-9-]//g')
    # 标准化版本：去除前导 V/v
    IMG_VERSION=$(echo "${RAW_VERSION}" | sed 's/^[Vv]//')
    # 实例编号：每个镜像从 001 起始（预留同镜像多容器扩展）
    INSTANCE="001"

    PORT=$((BASE_PORT + INDEX))
    IMAGE="dcp-model-${IMG_NAME}:${IMG_VERSION}"
    CONTAINER_NAME="${IMG_NAME}-${INSTANCE}"

    echo "  package_digest: ${PACKAGE_DIGEST}"
    echo "  name:      ${RAW_NAME}"
    echo "  image:     ${IMAGE}"
    echo "  container: ${CONTAINER_NAME}"

    # ① 宿主机解压 ZIP 到临时目录
    EXTRACT_DIR="${TMP_DIR}/${PACKAGE_DIGEST}"
    mkdir -p "${EXTRACT_DIR}"
    echo "  解压 ${ZIP_NAME}.zip → ${EXTRACT_DIR}"
    if ! unzip -o "${ZIP_FILE}" -d "${EXTRACT_DIR}"; then
        echo "  ❌ ZIP 解压失败: ${ZIP_FILE}"
        rm -rf "${EXTRACT_DIR}"
        exit 1
    fi

    # 校验解压结果：确保关键文件存在
    if [ ! -f "${EXTRACT_DIR}/model_info.json" ]; then
        echo "  ❌ 解压目录中缺少 model_info.json: ${EXTRACT_DIR}"
        echo "  内容: $(ls "${EXTRACT_DIR}" 2>/dev/null || echo '(空)')"
        rm -rf "${EXTRACT_DIR}"
        exit 1
    fi
    if [ ! -d "${EXTRACT_DIR}/lib" ]; then
        echo "  ❌ 解压目录中缺少 lib/ 目录: ${EXTRACT_DIR}"
        echo "  内容: $(ls "${EXTRACT_DIR}" 2>/dev/null || echo '(空)')"
        rm -rf "${EXTRACT_DIR}"
        exit 1
    fi
    echo "  解压完成: $(find "${EXTRACT_DIR}" -type f | wc -l) 个文件"

    # ② 构建薄镜像（仅 FROM + COPY + ENTRYPOINT，秒级完成）
    if ! docker build \
        --pull=false \
        --platform "linux/${ARCH}" \
        -f "${SCRIPT_DIR}/../Dockerfile.plugin" \
        --build-arg "RUNTIME_BASE=${PLUGIN_BASE_IMAGE}" \
        --build-arg "MODEL_DIR=.tmp/${PACKAGE_DIGEST}" \
        -t "${IMAGE}" \
        "${PROJECT_DIR}"; then
        echo "  ❌ Docker 镜像构建失败: ${IMAGE}"
        rm -rf "${EXTRACT_DIR}"
        exit 1
    fi

    # ③ 清理临时解压目录
    rm -rf "${EXTRACT_DIR}"

    # 写入 compose service 定义
    cat >> "${OUTPUT_COMPOSE}" << SERVICE
  ${IMG_NAME}:
    image: ${IMAGE}
    pull_policy: never
    container_name: ${CONTAINER_NAME}
    network_mode: host
    volumes:
      - ./config:/opt/dcp/conf:ro
      - dcp-logs:/opt/dcp/logs
      - /etc/localtime:/etc/localtime:ro
    environment:
      DCP_PLUGIN_PORT: "${PORT}"
      DCP_REGISTER_TO: "127.0.0.1:8710"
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
echo "  基础镜像: ${PLUGIN_BASE_IMAGE}"
echo "  插件镜像: ${INDEX} 个"
echo "  Compose:  ${OUTPUT_COMPOSE}"
echo ""
echo "启动: docker-compose up -d"

#!/bin/bash
# 构建 DCP 离线基础镜像并导出为 tar.gz
#
# 此镜像包含编译工具链 + 预编译依赖（OpenSSL/Protobuf/yaml-cpp/brpc），
# 用于替代 ubuntu:20.04 作为 Dockerfile.standalone 的 builder 阶段基础镜像，
# 消除离线环境下的 apt 依赖。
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
ARCH="$(uname -m)"
case "${ARCH}" in
    x86_64)       PKG_ARCH="amd64" ;;
    aarch64|arm64) PKG_ARCH="arm64" ;;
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
    "third_party/src/openssl-3.0.13.tar.gz"
    "third_party/src/protobuf-3.21.12.tar.gz"
    "third_party/src/yaml-cpp-0.8.0.tar.gz"
    "third_party/src/brpc-1.16.0.tar.gz"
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
# 构建
# ---------------------------------------------------------------------------
echo "--- 构建镜像 ---"
cd "${PROJECT_DIR}"
docker build \
    ${CACHE_ARG} \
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

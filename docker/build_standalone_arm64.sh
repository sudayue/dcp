#!/bin/bash
# DCP Standalone arm64 离线 Docker 构建脚本
#
# 前置条件：
#   1. arm64 (aarch64) 宿主机，已安装 Docker
#   2. 本项目完整源码（含 third_party/src/*.tar.gz 全部依赖源码）
#
# 离线环境补充步骤（无网络时）：
#   如果 Docker 中没有 ubuntu:20.04 arm64 镜像，先加载：
#     gunzip -c docker/ubuntu-20.04-arm64.tar.gz | docker load
#
# 用法：
#   chmod +x docker/build_standalone_arm64.sh
#   ./docker/build_standalone_arm64.sh [镜像标签]
#
# 默认标签：dcp-standalone:latest-arm64

set -euo pipefail

TAG="${1:-dcp-standalone:latest-arm64}"
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

echo "=== DCP Standalone arm64 Docker 构建 ==="
echo "  项目目录: ${PROJECT_DIR}"
echo "  镜像标签: ${TAG}"
echo "  架构:     $(uname -m)"
echo ""

# 验证架构
ARCH=$(uname -m)
if [[ "${ARCH}" != "aarch64" && "${ARCH}" != "arm64" ]]; then
    echo "⚠️  当前架构是 ${ARCH}，非 arm64。"
    echo "   如需交叉编译请手动执行："
    echo "   docker build --platform linux/arm64 -t ${TAG} -f docker/Dockerfile.standalone ."
    exit 1
fi

# 离线环境：自动加载基础镜像
BASE_IMAGE="ubuntu:20.04"
BASE_TARBALL="${PROJECT_DIR}/docker/ubuntu-20.04-arm64.tar.gz"
if ! docker image inspect "${BASE_IMAGE}" &>/dev/null; then
    if [[ -f "${BASE_TARBALL}" ]]; then
        echo "--- 离线加载基础镜像 ---"
        gunzip -c "${BASE_TARBALL}" | docker load
        echo "已加载: ${BASE_IMAGE}"
    else
        echo "❌ 基础镜像 ${BASE_IMAGE} 不存在，且 ${BASE_TARBALL} 未找到"
        echo "   请先在有网机器上执行：docker pull ${BASE_IMAGE}"
        exit 1
    fi
fi

# 验证必要文件
echo "--- 验证构建材料 ---"
REQUIRED_FILES=(
    "docker/Dockerfile.standalone"
    "docker/setup_third_party_deps.sh"
    "third_party/src/brpc-1.16.0.tar.gz"
    "third_party/src/openssl-3.0.13.tar.gz"
    "third_party/src/protobuf-3.21.12.tar.gz"
    "third_party/src/yaml-cpp-0.8.0.tar.gz"
    "config/dcp.yaml"
)
ALL_OK=true
for f in "${REQUIRED_FILES[@]}"; do
    if [[ -f "${PROJECT_DIR}/${f}" ]]; then
        echo "  [OK] ${f}"
    else
        echo "  [MISSING] ${f}"
        ALL_OK=false
    fi
done
if [[ "${ALL_OK}" != "true" ]]; then
    echo "❌ 缺少构建材料，退出"
    exit 1
fi
echo ""

# 构建
echo "--- 开始 Docker 构建（arm64 原生编译）---"
cd "${PROJECT_DIR}"
docker build \
    --platform linux/arm64 \
    -t "${TAG}" \
    -f docker/Dockerfile.standalone \
    .

echo ""
echo "=== 构建完成 ==="
echo "镜像: ${TAG}"
docker images "${TAG}"

echo ""
echo "--- 清理构建缓存 ---"
docker builder prune -f
echo ""

echo "--- 磁盘使用 ---"
docker system df

echo ""
echo "=== 验证镜像 ==="
echo "docker run --rm ${TAG} --help"
echo ""
echo "=== 运行容器 ==="
echo "docker run -d --name dcp-standalone -p 8710:8710 \\"
echo "  -v /path/to/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro \\"
echo "  -v /path/to/plugins:/opt/dcp/plugins:ro \\"
echo "  ${TAG}"

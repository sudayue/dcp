#!/bin/bash
# DCP Platform Docker 统一构建脚本（自动适配 amd64 / arm64）
#
# 用法:
#   ./docker/scripts/build.sh [选项]
#
# 选项:
#   --tag TAG       镜像标签（默认: dcp-platform:latest）
#   --no-cache      禁用构建缓存（完全重新构建）
#
# 示例:
#   ./docker/scripts/build.sh                           # 默认构建
#   ./docker/scripts/build.sh --tag dcp-platform:v1   # 指定标签
#   ./docker/scripts/build.sh --no-cache                # 全量重新构建
#
# 前置条件:
#   1. 已安装 Docker
#   2. ubuntu:24.04 基础镜像（离线环境自动从 docker/images/ 下 tarball 加载）

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

# ---------------------------------------------------------------------------
# 参数解析
# ---------------------------------------------------------------------------
TAG="dcp-platform:latest"
CACHE_ARGS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --tag)
            TAG="$2"
            shift 2
            ;;
        --no-cache)
            CACHE_ARGS=(--no-cache)
            shift
            ;;
        -h|--help)
            sed -n '2,20p' "$0" | sed 's/^# //'
            exit 0
            ;;
        *)
            echo "未知参数: $1"
            echo "用法: $0 [--tag TAG] [--no-cache]"
            exit 1
            ;;
    esac
done

# ---------------------------------------------------------------------------
# 架构检测
# ---------------------------------------------------------------------------
ARCH="$(uname -m)"
case "${ARCH}" in
    x86_64)       PLATFORM="linux/amd64"; PKG_ARCH="amd64" ;;
    aarch64|arm64) PLATFORM="linux/arm64";  PKG_ARCH="arm64" ;;
    *)
        echo "❌ 不支持的架构: ${ARCH}"
        echo "   支持: x86_64 / aarch64"
        exit 1
        ;;
esac

BASE_TARBALL="${PROJECT_DIR}/docker/images/ubuntu-24.04-${PKG_ARCH}.tar.gz"
BUILD_BASE_TARBALL="${PROJECT_DIR}/docker/images/dcp-build-base-24.04-${PKG_ARCH}.tar.gz"

echo "=== DCP Platform Docker 构建 ==="
echo "  项目目录: ${PROJECT_DIR}"
echo "  镜像标签: ${TAG}"
echo "  目标平台: ${PLATFORM}"
echo "  本地架构: ${ARCH}"
echo ""

# ---------------------------------------------------------------------------
# 基础镜像检查 / 离线加载
# ---------------------------------------------------------------------------
BASE_IMAGE="ubuntu:24.04"
if ! docker image inspect "${BASE_IMAGE}" &>/dev/null; then
    if [[ -f "${BASE_TARBALL}" ]]; then
        echo "--- 离线加载基础镜像 ---"
        gunzip -c "${BASE_TARBALL}" | docker load
        echo "已加载: ${BASE_IMAGE}"
    else
        echo "⏳ 拉取基础镜像（需要网络）..."
        docker pull "${BASE_IMAGE}"
    fi
fi
echo ""

# ---------------------------------------------------------------------------
# 构建基础镜像检查 / 离线加载
# ---------------------------------------------------------------------------
BUILD_BASE_IMAGE="dcp-build-base:24.04-${PKG_ARCH}"
if ! docker image inspect "${BUILD_BASE_IMAGE}" &>/dev/null; then
    if [[ -f "${BUILD_BASE_TARBALL}" ]]; then
        echo "--- 离线加载构建基础镜像 ---"
        gunzip -c "${BUILD_BASE_TARBALL}" | docker load
        echo "已加载: ${BUILD_BASE_IMAGE}"
    else
        echo "⚠️  ${BUILD_BASE_IMAGE} 不可用，委托 build_base_image.sh 首次构建（需联网：宿主机生成 Conan cache 后构建镜像）..."
        # build_base_image.sh 负责：宿主机 dependencies.py source-cache 生成 cache →
        # docker build --build-arg CACHE_FILE 注入 → 导出 tar.gz。直接裸 docker build
        # 会因 Dockerfile.build-base 的 COPY ${CACHE_FILE} 失败（cache 文件不在上下文）。
        bash "${SCRIPT_DIR}/build_base_image.sh"
        echo "已构建: ${BUILD_BASE_IMAGE}"
    fi
else
    echo "已找到: ${BUILD_BASE_IMAGE}"
fi
echo ""

# ---------------------------------------------------------------------------
# 构建材料验证
# ---------------------------------------------------------------------------
echo "--- 验证构建材料 ---"
REQUIRED_FILES=(
    "docker/Dockerfile.platform"
    "docker/Dockerfile.build-base"
    "conanfile.py"
    "config/platform/example.platform.yaml"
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

# ---------------------------------------------------------------------------
# 构建
# ---------------------------------------------------------------------------
echo "--- 开始 Docker 构建 ---"
cd "${PROJECT_DIR}"
docker build \
    --platform "${PLATFORM}" \
    --build-arg BUILD_BASE="${BUILD_BASE_IMAGE}" \
    "${CACHE_ARGS[@]}" \
    -t "${TAG}" \
    -f docker/Dockerfile.platform \
    .

echo ""
echo "=== 构建完成 ==="
docker images "${TAG}"
echo ""
echo "验证: docker run --rm ${TAG} --help"
echo "运行: docker run -d --name dcp -p 8710:8710 ${TAG}"

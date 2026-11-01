#!/bin/bash
# 构建 DCP 构建基础镜像（Conan 版）并导出为 tar.gz
#
# 此镜像固化编译工具链 + Conan 2 预编译依赖缓存（/root/.conan2），
# 作为 Dockerfile.platform / Dockerfile.plugin-base 的 builder 阶段基础镜像。
# 首次构建需联网（Conan 从 ConanCenter 拉取并编译依赖）；导出后离线环境 docker load 复用，
# 后续构建禁用 remote；仅编译器和配置匹配时复用 binary，缺包仍从缓存源码编译。
#
# 用法:
#   ./docker/scripts/build_base_image.sh              # 默认构建 + 导出
#   ./docker/scripts/build_base_image.sh --no-cache   # 全量重新构建
#   ./docker/scripts/build_base_image.sh --output /path/to/new-image.tar.gz
#
# 输出（docker/images/ 目录下）:
#   dcp-build-base-24.04-amd64.tar.gz          # x86_64
#   dcp-build-base-24.04-arm64.tar.gz          # arm64

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

# ---------------------------------------------------------------------------
# 参数解析
# ---------------------------------------------------------------------------
# 架构检测在 TAG 赋值之前完成
# 注意：镜像 tag 用 PKG_ARCH（amd64/arm64），但 Conan cache 文件名用 ARCH_TOKEN
# （amd64/aarch64，与 dependencies.py source-cache 命名一致）。两者不同，勿混用。
ARCH="$(uname -m)"
case "${ARCH}" in
    x86_64)       PKG_ARCH="amd64";  ARCH_TOKEN="amd64" ;;
    aarch64|arm64) PKG_ARCH="arm64"; ARCH_TOKEN="aarch64" ;;
    *)
        echo "❌ 不支持的架构: ${ARCH}"
        exit 1
        ;;
esac

OUTPUT="${PROJECT_DIR}/docker/images/dcp-build-base-24.04-${PKG_ARCH}.tar.gz"
TAG="dcp-build-base:24.04-${PKG_ARCH}"
CACHE_ARGS=()

while [[ $# -gt 0 ]]; do
    case "$1" in
        --tag)
            [[ $# -ge 2 && -n "$2" ]] || { echo "错误：--tag 需要镜像标签" >&2; exit 2; }
            TAG="$2"
            shift 2
            ;;
        --output)
            [[ $# -ge 2 && -n "$2" ]] || { echo "错误：--output 需要归档路径" >&2; exit 2; }
            OUTPUT="$(realpath -m -- "$2")"
            shift 2
            ;;
        --no-cache)
            CACHE_ARGS=(--no-cache)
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

# 在下载、缓存准备和镜像构建前拒绝占用；归档入口仍须复核后续竞争。
[[ ! -e "${OUTPUT}" && ! -L "${OUTPUT}" ]] || {
    echo "错误：输出归档已存在，请用 --output 指定新路径：${OUTPUT}" >&2
    exit 1
}

echo "=== DCP 构建基础镜像 ==="
echo "  镜像标签: ${TAG}"
echo "  输出文件: ${OUTPUT}"
echo "  架构:     ${ARCH} (${PKG_ARCH})"
echo ""

# ---------------------------------------------------------------------------
# 基础镜像检查
# ---------------------------------------------------------------------------
if ! docker image inspect ubuntu:24.04 &>/dev/null; then
    BASE_TB="${PROJECT_DIR}/docker/images/ubuntu-24.04-${PKG_ARCH}.tar.gz"
    if [[ -f "${BASE_TB}" ]]; then
        echo "--- 离线加载 ubuntu:24.04 ---"
        gunzip -c "${BASE_TB}" | docker load
    else
        echo "⏳ 拉取 ubuntu:24.04（需要网络）..."
        docker pull ubuntu:24.04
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
# cache 文件名与 source-cache 子命令一致：dcp_source_cache_v<ver>_<ARCH_TOKEN>_release.tgz
# ARCH_TOKEN 用 amd64/aarch64（注意不是镜像 tag 的 arm64）。
DCP_VERSION="$(python3 "${PROJECT_DIR}/scripts/build/dependencies.py" version)"
CACHE_FILE_NAME="dcp_source_cache_v${DCP_VERSION}_${ARCH_TOKEN}_release.tgz"
CACHE_FILE_PATH="${PROJECT_DIR}/.cache/source/${CACHE_FILE_NAME}"

if [[ -f "${CACHE_FILE_PATH}" ]]; then
    echo "--- 复用已有 Conan 缓存: ${CACHE_FILE_NAME} ---"
else
    echo "--- 未找到 ${CACHE_FILE_NAME}，在宿主机联网生成（dependencies.py source-cache，约 10-15 分钟）---"
    # 在宿主机联网下载 + 编译 Conan 依赖并打包 cache，规避容器内 ConanCenter/github 超时
    python3 "${PROJECT_DIR}/scripts/build/dependencies.py" source-cache release "${ARCH_TOKEN}"
    if [[ ! -f "${CACHE_FILE_PATH}" ]]; then
        echo "❌ dependencies.py source-cache 未生成 ${CACHE_FILE_PATH}" >&2
        exit 1
    fi
fi
echo ""

# ---------------------------------------------------------------------------
# 构建
# ---------------------------------------------------------------------------
[[ -f "${CACHE_FILE_PATH}.sha256" ]] || { echo "错误：缓存缺少 SHA256 校验文件" >&2; exit 1; }
(cd "${PROJECT_DIR}" && sha256sum -c "${CACHE_FILE_PATH}.sha256")
echo "--- 构建镜像 ---"
cd "${PROJECT_DIR}"
docker build \
    "${CACHE_ARGS[@]}" \
    --build-arg "CACHE_FILE=.cache/source/${CACHE_FILE_NAME}" \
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
bash "${SCRIPT_DIR}/package.sh" "${TAG}" "${OUTPUT}"
echo "  ${OUTPUT}"
echo "  大小: $(du -h "${OUTPUT}" | cut -f1)"

echo ""
echo "=== 完成 ==="
echo "离线机器上加载: gunzip -c '${OUTPUT}' | docker load"

# 保留输入缓存归档，后续构建和离线交付可复用。

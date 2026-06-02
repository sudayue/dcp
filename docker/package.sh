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
PROJECT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"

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

# 输出到 dist/ 目录
DIST_DIR="${PROJECT_DIR}/dist"
mkdir -p "${DIST_DIR}"
OUTPUT_PATH="${DIST_DIR}/${OUTPUT}"

# ---------------------------------------------------------------------------
# 验证镜像存在
# ---------------------------------------------------------------------------
if ! docker image inspect "${TAG}" &>/dev/null; then
    echo "❌ 镜像 ${TAG} 不存在"
    echo "   请先运行: ./docker/build.sh --tag ${TAG}"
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
cp "${PROJECT_DIR}/docker/README.md" "${STAGE_PKG}/DEPLOY.md"
echo "  docker-compose.standalone.yml"
echo "  DEPLOY.md"

if [[ "${WITH_CONFIG}" == "true" ]]; then
    cp "${PROJECT_DIR}/config/dcp.yaml" "${STAGE_PKG}/dcp.yaml"
    echo "  dcp.yaml"
fi

# 生成安装说明
cat > "${STAGE_PKG}/INSTALL.txt" << 'EOF'
=== DCP Standalone Docker 离线安装说明 ===

1. 加载镜像:
   gunzip -c dcp-standalone.tar.gz | docker load

2. （可选）准备配置文件:
   cp dcp.yaml /path/to/config/dcp.yaml      # 按需修改端口等参数

3. 使用 Docker Compose 启动:
   docker-compose -f docker-compose.standalone.yml up -d

   或直接 docker run:
   docker run -d --name dcp-standalone -p 8710:8710 \
     -v /path/to/dcp.yaml:/opt/dcp/conf/dcp.yaml:ro \
     dcp-standalone:latest

4. 验证:
   curl http://localhost:8710/status
EOF
echo "  INSTALL.txt"

# 生成导入脚本
cat > "${STAGE_PKG}/install.sh" << 'SCRIPT'
#!/bin/bash
# DCP Standalone 一键安装脚本
set -euo pipefail
echo "=== DCP Standalone 安装 ==="
echo "1. 加载 Docker 镜像..."
gunzip -c "$(dirname "$0")/dcp-standalone.tar.gz" | docker load
echo "2. 镜像已加载"
echo ""
echo "启动容器："
echo "  docker run -d --name dcp-standalone -p 8710:8710 dcp-standalone:latest"
echo ""
echo "或使用 Compose："
echo "  docker-compose -f $(dirname "$0")/docker-compose.standalone.yml up -d"
SCRIPT
chmod +x "${STAGE_PKG}/install.sh"
echo "  install.sh"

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

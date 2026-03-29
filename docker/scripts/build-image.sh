#!/bin/bash
#
# DCP Docker镜像构建脚本
# 分离构建：宿主机编译 -> 打包产物 -> Docker镜像
#
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DCP_ROOT="$(cd "${SCRIPT_DIR}/../.." && pwd)"
ARCH="$(uname -m)"

usage() {
    cat <<'EOF'
用法:
  ./build-image.sh [release|debug]

示例:
  ./build-image.sh release
EOF
}

MODE="${1:-release}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"

case "${MODE}" in
    debug|release) ;;
    *)
        usage
        exit 1
        ;;
esac

cd "${DCP_ROOT}"

# Step 1: Build on host
echo "=== Building DCP (${MODE}) ==="
if [[ ! -f "bin/build.sh" ]]; then
    echo "错误: bin/build.sh 不存在" >&2
    exit 1
fi
./bin/build.sh "${MODE}"

# Step 2: Package the build
echo "=== Packaging DCP (${MODE}) ==="
./bin/package.sh "${MODE}"

# Step 3: Extract package for Docker
echo "=== Extracting package for Docker ==="
DIST_DIR="${DCP_ROOT}/dist"
PACKAGE_VERSION="dev"
VERSION_FILE="${DCP_ROOT}/scripts/release/VERSION"
if [[ -f "${VERSION_FILE}" ]]; then
    PACKAGE_VERSION="$(sed -n 's/^VERSION=//p' "${VERSION_FILE}" | head -n 1)"
fi

PACKAGE_NAME="dcp-${PACKAGE_VERSION}-${MODE}-${ARCH}"
TARBALL_PATH="${DIST_DIR}/${PACKAGE_NAME}.tar.gz"

if [[ ! -f "${TARBALL_PATH}" ]]; then
    echo "错误: 打包文件不存在: ${TARBALL_PATH}" >&2
    exit 1
fi

# Create docker stage directory
DOCKER_STAGE="/tmp/dcp-docker-stage"
rm -rf "${DOCKER_STAGE}"
mkdir -p "${DOCKER_STAGE}"
tar -xzf "${TARBALL_PATH}" -C "${DOCKER_STAGE}"

# Step 4: Copy artifacts to docker directory
echo "=== Copying artifacts to docker directory ==="
rm -rf "${DCP_ROOT}/docker/output"
mkdir -p "${DCP_ROOT}/docker/output"

cp -r "${DOCKER_STAGE}/${PACKAGE_NAME}/." "${DCP_ROOT}/docker/output/"

# Step 5: Build Docker image
echo "=== Building Docker image ==="
cd "${DCP_ROOT}/docker"
docker build -f Dockerfile -t dcp:latest .

# Cleanup
echo "=== Cleanup ==="
rm -rf "${DOCKER_STAGE}"
rm -rf "${DCP_ROOT}/docker/output"

echo ""
echo "=== Docker image built successfully ==="
echo "Image: dcp:latest"
echo ""
echo "Next steps:"
echo "  1. Run: cd docker && ./scripts/start.sh"
echo "  2. Or use: cd docker && docker-compose up"

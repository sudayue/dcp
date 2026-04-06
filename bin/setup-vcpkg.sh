#!/usr/bin/env bash
# Vcpkg 安装和引导脚本
# 自动下载并安装 vcpkg 工具

set -euo pipefail
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

echo "========================================="
echo "DCP Vcpkg Setup"
echo "========================================="
echo ""

# 检查 vcpkg 是否已存在
if [ -f "${ROOT_DIR}/vcpkg/vcpkg" ]; then
    echo "✓ Vcpkg already installed at: ${ROOT_DIR}/vcpkg"
    echo ""
    echo "Version:"
    "${ROOT_DIR}/vcpkg/vcpkg" version
    echo ""
    echo "To update vcpkg:"
    echo "  cd vcpkg && git pull && ./bootstrap-vcpkg.sh"
    exit 0
fi

# 检查是否有 vcpkg 目录（可能未引导）
if [ -d "${ROOT_DIR}/vcpkg" ]; then
    echo "Vcpkg directory exists but not bootstrapped."
    echo "Bootstrapping vcpkg..."
    cd "${ROOT_DIR}/vcpkg"
    ./bootstrap-vcpkg.sh
    echo "✓ Vcpkg bootstrapped successfully"
    exit 0
fi

# 下载和安装 vcpkg
echo "Installing vcpkg..."
echo ""

# 检查 git
if ! command -v git &> /dev/null; then
    echo "Error: git is required but not installed."
    echo "Install git first:"
    echo "  sudo apt-get install git"
    exit 1
fi

# 克隆 vcpkg（使用 depth 1 减少下载量）
echo "Cloning vcpkg repository..."
git clone --depth 1 https://github.com/microsoft/vcpkg.git "${ROOT_DIR}/vcpkg"

echo ""
echo "Bootstrapping vcpkg..."
cd "${ROOT_DIR}/vcpkg"
./bootstrap-vcpkg.sh

echo ""
echo "========================================="
echo "✓ Vcpkg installed successfully!"
echo "========================================="
echo ""
echo "Location: ${ROOT_DIR}/vcpkg"
echo ""
echo "Next steps:"
echo "  1. Build the project:"
echo "     bin/build.sh debug"
echo ""
echo "  2. Export cache (after first build):"
echo "     bin/vcpkg-cache.sh export"
echo ""
echo "  3. Export SDK for offline use:"
echo "     bin/vcpkg-export-sdk.sh"
echo ""

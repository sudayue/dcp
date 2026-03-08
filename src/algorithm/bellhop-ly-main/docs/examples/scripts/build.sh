#!/bin/bash
# BellhopLY 示例代码编译脚本
# 用于编译 docs/examples/src 目录下的示例代码

set -e  # 遇错即停

# 获取脚本所在目录（绝对路径）
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
EXAMPLES_DIR="$(dirname "$SCRIPT_DIR")"
SRC_DIR="$EXAMPLES_DIR/src"
BUILD_DIR="$EXAMPLES_DIR/build"
PROJECT_ROOT="$(dirname "$(dirname "$EXAMPLES_DIR")")"

echo "=== BellhopLY 示例代码编译 ==="
echo "项目根目录: $PROJECT_ROOT"
echo "源码目录: $SRC_DIR"
echo "输出目录: $BUILD_DIR"
echo ""

# 创建编译目录
mkdir -p "$BUILD_DIR"

# 检查源文件是否存在
if [ ! -f "$SRC_DIR/test_examples.cpp" ]; then
    echo "[ERROR] 源文件不存在: $SRC_DIR/test_examples.cpp"
    exit 1
fi

# 编译 test_examples.cpp
echo "[COMPILE] test_examples.cpp ..."
g++ -std=c++17 \
    -I"$PROJECT_ROOT/include" \
    -I"$PROJECT_ROOT/eigen" \
    -I"$PROJECT_ROOT" \
    -c "$SRC_DIR/test_examples.cpp" \
    -o "$BUILD_DIR/test_examples.o"

if [ $? -eq 0 ]; then
    echo "[SUCCESS] 编译完成: $BUILD_DIR/test_examples.o"
else
    echo "[ERROR] 编译失败"
    exit 1
fi

echo ""
echo "=== 编译完成 ==="

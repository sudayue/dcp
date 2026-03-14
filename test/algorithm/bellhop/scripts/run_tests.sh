#!/bin/bash
#
# BellhopLY 测试运行脚本
# 用于编译和运行所有 BellhopLY 测试
#

set -e

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m' # No Color

# 获取脚本所在目录
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TEST_DIR="$(dirname "$SCRIPT_DIR")"
PROJECT_ROOT="$(cd "$TEST_DIR/../.." && pwd)"
BUILD_DIR="${PROJECT_ROOT}/build/debug"
if [ ! -d "$BUILD_DIR" ]; then
    BUILD_DIR="${PROJECT_ROOT}/build"
fi

echo "=========================================="
echo "BellhopLY 测试框架"
echo "=========================================="
echo "项目根目录: ${PROJECT_ROOT}"
echo "构建目录: ${BUILD_DIR}"
echo ""

# 解析参数
RUN_UNIT=true
RUN_INTEGRATION=true
RUN_SYSTEM=true
VERBOSE=false

while [[ $# -gt 0 ]]; do
    case $1 in
        --unit-only)
            RUN_INTEGRATION=false
            RUN_SYSTEM=false
            shift
            ;;
        --integration-only)
            RUN_UNIT=false
            RUN_SYSTEM=false
            shift
            ;;
        --system-only)
            RUN_UNIT=false
            RUN_INTEGRATION=false
            shift
            ;;
        --verbose|-v)
            VERBOSE=true
            shift
            ;;
        --help|-h)
            echo "用法: $0 [选项]"
            echo ""
            echo "选项:"
            echo "  --unit-only         仅运行单元测试"
            echo "  --integration-only  仅运行集成测试"
            echo "  --system-only       仅运行系统测试"
            echo "  --verbose, -v       显示详细输出"
            echo "  --help, -h          显示此帮助信息"
            exit 0
            ;;
        *)
            echo -e "${RED}未知选项: $1${NC}"
            exit 1
            ;;
    esac
done

# 创建构建目录
if [ ! -d "$BUILD_DIR" ]; then
    echo -e "${YELLOW}创建构建目录...${NC}"
    mkdir -p "$BUILD_DIR"
fi

# 配置 CMake
echo -e "${YELLOW}配置 CMake...${NC}"
cd "$BUILD_DIR"
cmake .. -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON

# 编译测试
echo ""
echo -e "${YELLOW}编译测试...${NC}"
make dcp_bellhop_interface_test dcp_bellhop_params_test dcp_bellhop_calculation_test dcp_bellhop_e2e_test -j$(nproc)

# 运行测试函数
run_test() {
    local test_name=$1
    local test_binary="${BUILD_DIR}/${test_name}"
    if [ ! -f "$test_binary" ]; then
        test_binary="${BUILD_DIR}/test/algorithm/bellhop/${test_name}"
    fi
    
    echo ""
    echo "------------------------------------------"
    echo -e "${YELLOW}运行测试: ${test_name}${NC}"
    echo "------------------------------------------"
    
    if [ ! -f "$test_binary" ]; then
        echo -e "${RED}错误: 测试可执行文件不存在: ${test_name}${NC}"
        return 1
    fi
    
    local output_filter=""
    if [ "$VERBOSE" = false ]; then
        output_filter="--gtest_output=xml:${BUILD_DIR}/test_results/${test_name}.xml"
    fi
    
    mkdir -p "${BUILD_DIR}/test_results"
    
    if "$test_binary" $output_filter; then
        echo -e "${GREEN}测试通过: ${test_name}${NC}"
        return 0
    else
        echo -e "${RED}测试失败: ${test_name}${NC}"
        return 1
    fi
}

# 测试计数器
TOTAL_TESTS=0
PASSED_TESTS=0
FAILED_TESTS=0

# 运行单元测试
if [ "$RUN_UNIT" = true ]; then
    echo ""
    echo "=========================================="
    echo "单元测试"
    echo "=========================================="
    
    TOTAL_TESTS=$((TOTAL_TESTS + 2))
    
    if run_test "dcp_bellhop_interface_test"; then
        PASSED_TESTS=$((PASSED_TESTS + 1))
    else
        FAILED_TESTS=$((FAILED_TESTS + 1))
    fi
    
    if run_test "dcp_bellhop_params_test"; then
        PASSED_TESTS=$((PASSED_TESTS + 1))
    else
        FAILED_TESTS=$((FAILED_TESTS + 1))
    fi
fi

# 运行集成测试
if [ "$RUN_INTEGRATION" = true ]; then
    echo ""
    echo "=========================================="
    echo "集成测试"
    echo "=========================================="
    
    TOTAL_TESTS=$((TOTAL_TESTS + 1))
    
    if run_test "dcp_bellhop_calculation_test"; then
        PASSED_TESTS=$((PASSED_TESTS + 1))
    else
        FAILED_TESTS=$((FAILED_TESTS + 1))
    fi
fi

# 运行系统测试
if [ "$RUN_SYSTEM" = true ]; then
    echo ""
    echo "=========================================="
    echo "系统测试"
    echo "=========================================="
    
    TOTAL_TESTS=$((TOTAL_TESTS + 1))
    
    if run_test "dcp_bellhop_e2e_test"; then
        PASSED_TESTS=$((PASSED_TESTS + 1))
    else
        FAILED_TESTS=$((FAILED_TESTS + 1))
    fi
fi

# 输出测试报告
echo ""
echo "=========================================="
echo "测试报告"
echo "=========================================="
echo -e "总测试数: ${TOTAL_TESTS}"
echo -e "${GREEN}通过: ${PASSED_TESTS}${NC}"
if [ $FAILED_TESTS -gt 0 ]; then
    echo -e "${RED}失败: ${FAILED_TESTS}${NC}"
else
    echo -e "失败: ${FAILED_TESTS}"
fi
echo "=========================================="

# 返回退出码
if [ $FAILED_TESTS -gt 0 ]; then
    exit 1
else
    exit 0
fi

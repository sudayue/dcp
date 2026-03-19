#!/bin/bash
#
# DCP 完整测试运行脚本
# 用于编译和运行所有 DCP 测试（Common, Master, Worker, HTTP, Bellhop）
#

set -e

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# 获取脚本所在目录
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TEST_DIR="$(dirname "$SCRIPT_DIR")"
PROJECT_ROOT="$(dirname "$TEST_DIR")"
BUILD_DIR="${PROJECT_ROOT}/build/debug"

# 如果 build/debug 不存在，回退到 build
if [ ! -d "$BUILD_DIR" ]; then
    BUILD_DIR="${PROJECT_ROOT}/build"
fi

echo "=========================================="
echo "DCP 测试框架"
echo "=========================================="
echo "项目根目录: ${PROJECT_ROOT}"
echo "构建目录: ${BUILD_DIR}"
echo ""

# 解析参数
RUN_UNIT=true
RUN_INTEGRATION=true
RUN_SYSTEM=true
RUN_MODULE=""
VERBOSE=false
COVERAGE=false
RUN_HTTP_E2E=false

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
        --module)
            RUN_MODULE="$2"
            shift 2
            ;;
        --verbose|-v)
            VERBOSE=true
            shift
            ;;
        --coverage)
            COVERAGE=true
            shift
            ;;
        --http-e2e)
            RUN_HTTP_E2E=true
            shift
            ;;
        --help|-h)
            echo "用法: $0 [选项]"
            echo ""
            echo "选项:"
            echo "  --unit-only         仅运行单元测试"
            echo "  --integration-only  仅运行集成测试"
            echo "  --system-only       仅运行系统测试"
            echo "  --module <name>     仅运行指定模块（common/master/worker/bellhop）"
            echo "  --verbose, -v       显示详细输出"
            echo "  --coverage          生成覆盖率报告"
            echo "  --http-e2e          运行 HTTP 端到端冒烟测试（bin/http_smoke.sh）"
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

# 检测是否使用 Ninja 或 Make
# 优先检查现有构建系统，确保文件完整
if [ -f "build.ninja" ] && [ -f "CMakeFiles/rules.ninja" ]; then
    # 已有完整 Ninja 构建文件
    BUILD_CMD="ninja"
    echo -e "${GREEN}使用 Ninja 构建${NC}"
elif [ -f "Makefile" ] && [ -f "CMakeCache.txt" ]; then
    # 已有完整 Makefile
    BUILD_CMD="make"
    echo -e "${GREEN}使用 Make 构建${NC}"
elif command -v ninja &> /dev/null; then
    # 使用 Ninja 构建
    rm -rf CMakeCache.txt CMakeFiles build.ninja 2>/dev/null || true
    cmake .. -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON -G Ninja
    BUILD_CMD="ninja"
    echo -e "${GREEN}使用 Ninja 构建${NC}"
else
    # 使用 Make 构建
    rm -rf CMakeCache.txt CMakeFiles Makefile 2>/dev/null || true
    cmake .. -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
    BUILD_CMD="make"
    echo -e "${GREEN}使用 Make 构建${NC}"
fi

# 编译测试
echo ""
echo -e "${YELLOW}编译测试...${NC}"

# 定义所有测试目标（按模块和类型分类）
# 冒烟测试
SMOKE_TESTS="dcp_smoke_test"

# Common 模块单元测试
COMMON_TESTS="dcp_common_model_validation_test dcp_common_generic_shard_processor_test dcp_common_plugin_loader_test dcp_common_result_merger_test"

# Master 模块单元测试
MASTER_UNIT_TESTS="dcp_master_service_test dcp_master_ha_config_test dcp_master_job_runtime_test dcp_master_algorithm_registry_test"

# Master 模块集成测试
MASTER_INTEGRATION_TESTS="dcp_master_scheduler_workflow_test dcp_master_cancel_flow_test dcp_master_http_service_test dcp_master_restful_routing_test dcp_master_circuit_breaker_test"

# Master 模块系统测试
MASTER_SYSTEM_TESTS="dcp_master_end_to_end_test dcp_master_ha_e2e_test"

# Worker 模块单元测试（BellhopAdapter 已迁移为插件，见 dcp_common_plugin_loader_test）
WORKER_UNIT_TESTS="dcp_worker_scheduler_client_test"

# Worker 模块集成测试
WORKER_INTEGRATION_TESTS="dcp_worker_execution_test"

# Bellhop 算法测试
BELLHOP_TESTS="dcp_bellhop_interface_test dcp_bellhop_params_test dcp_bellhop_calculation_test dcp_bellhop_shard_merge_equiv_test dcp_bellhop_e2e_test"

# 合并所有 Master 测试
MASTER_TESTS="$MASTER_UNIT_TESTS $MASTER_INTEGRATION_TESTS $MASTER_SYSTEM_TESTS"

# 合并所有 Worker 测试
WORKER_TESTS="$WORKER_UNIT_TESTS $WORKER_INTEGRATION_TESTS"

# 所有测试
ALL_TESTS="$SMOKE_TESTS $COMMON_TESTS $MASTER_TESTS $WORKER_TESTS $BELLHOP_TESTS"

# 根据 module 参数筛选
if [ ! -z "$RUN_MODULE" ]; then
    case $RUN_MODULE in
        common)
            ALL_TESTS="$COMMON_TESTS"
            ;;
        master)
            ALL_TESTS="$MASTER_TESTS"
            ;;
        worker)
            ALL_TESTS="$WORKER_TESTS"
            ;;
        bellhop)
            ALL_TESTS="$BELLHOP_TESTS"
            ;;
        *)
            echo -e "${RED}未知模块: $RUN_MODULE${NC}"
            exit 1
            ;;
    esac
fi

# 编译测试
if [ "$BUILD_CMD" = "ninja" ]; then
    $BUILD_CMD $ALL_TESTS
else
    $BUILD_CMD $ALL_TESTS -j$(nproc)
fi

# 重置 workers.list 为模板，避免测试间共享累积导致"全量失败、单测通过"
# 含占位 worker 条目，使任务分发有目标（RPC 会超时，但测试不依赖实际执行）
reset_workers_list() {
    local workers_file="${BUILD_DIR}/config/workers.list"
    mkdir -p "${BUILD_DIR}/config"
    cat > "$workers_file" << 'EOF'
# Worker list for brpc file:// naming service
# Auto-generated by dcp JobRuntime
# Format: ip:port (one per line)
127.0.0.1:19993
127.0.0.1:19994
127.0.0.1:19995

EOF
}

# 运行测试函数
run_test() {
    local test_name=$1
    local test_type=$2
    local reset_workers=${3:-false}
    
    # 根据测试类型筛选
    if [ "$test_type" = "unit" ] && [ "$RUN_UNIT" = "false" ]; then
        return 0
    fi
    if [ "$test_type" = "integration" ] && [ "$RUN_INTEGRATION" = "false" ]; then
        return 0
    fi
    if [ "$test_type" = "system" ] && [ "$RUN_SYSTEM" = "false" ]; then
        return 0
    fi
    
    # Master 相关测试前重置 workers.list，避免测试间共享累积导致间歇性失败
    if [ "$reset_workers" = "true" ]; then
        reset_workers_list
    fi
    
    echo ""
    echo "------------------------------------------"
    echo -e "${BLUE}运行测试: ${test_name} [${test_type}]${NC}"
    echo "------------------------------------------"
    
    local test_binary
    
    # CMake 默认将可执行文件输出到 build 根目录，优先尝试子目录路径，不存在则回退到根目录
    if [[ $test_name == dcp_common_* ]]; then
        test_binary="${BUILD_DIR}/test/common/${test_name}"
    elif [[ $test_name == dcp_master_* ]]; then
        test_binary="${BUILD_DIR}/test/master/${test_name}"
    elif [[ $test_name == dcp_worker_* ]]; then
        test_binary="${BUILD_DIR}/test/worker/${test_name}"
    elif [[ $test_name == dcp_bellhop_* ]]; then
        test_binary="${BUILD_DIR}/test/algorithm/bellhop/${test_name}"
    else
        test_binary="${BUILD_DIR}/test/${test_name}"
    fi
    if [ ! -f "$test_binary" ]; then
        test_binary="${BUILD_DIR}/${test_name}"
    fi
    
    if [ ! -f "$test_binary" ]; then
        echo -e "${RED}错误: 测试可执行文件不存在: ${test_binary}${NC}"
        return 1
    fi
    
    local output_filter=""
    if [ "$VERBOSE" = false ]; then
        output_filter="--gtest_output=xml:${BUILD_DIR}/test_results/${test_name}.xml"
    fi
    
    mkdir -p "${BUILD_DIR}/test_results"

    if "$test_binary" $output_filter; then
        echo -e "${GREEN}✓ 测试通过: ${test_name}${NC}"
        return 0
    else
        echo -e "${RED}✗ 测试失败: ${test_name}${NC}"
        return 1
    fi
}

# 测试计数器
TOTAL_TESTS=0
PASSED_TESTS=0
FAILED_TESTS=0

# 运行 Common 模块测试
if [ -z "$RUN_MODULE" ] || [ "$RUN_MODULE" = "common" ]; then
    echo ""
    echo "=========================================="
    echo "Common 模块测试"
    echo "=========================================="
    
    for test in $COMMON_TESTS; do
        TOTAL_TESTS=$((TOTAL_TESTS + 1))
        if run_test "$test" "unit"; then
            PASSED_TESTS=$((PASSED_TESTS + 1))
        else
            FAILED_TESTS=$((FAILED_TESTS + 1))
        fi
    done
fi

# 运行 Master 模块测试
if [ -z "$RUN_MODULE" ] || [ "$RUN_MODULE" = "master" ]; then
    echo ""
    echo "=========================================="
    echo "Master 模块测试"
    echo "=========================================="
    reset_workers_list

    # 单元测试
    if [ "$RUN_UNIT" = "true" ]; then
        for test in $MASTER_UNIT_TESTS; do
            TOTAL_TESTS=$((TOTAL_TESTS + 1))
            if run_test "$test" "unit" "true"; then
                PASSED_TESTS=$((PASSED_TESTS + 1))
            else
                FAILED_TESTS=$((FAILED_TESTS + 1))
            fi
        done
    fi
    
    # 集成测试
    if [ "$RUN_INTEGRATION" = "true" ]; then
        for test in $MASTER_INTEGRATION_TESTS; do
            TOTAL_TESTS=$((TOTAL_TESTS + 1))
            if run_test "$test" "integration" "true"; then
                PASSED_TESTS=$((PASSED_TESTS + 1))
            else
                FAILED_TESTS=$((FAILED_TESTS + 1))
            fi
        done
    fi
    
    # 系统测试
    if [ "$RUN_SYSTEM" = "true" ]; then
        for test in $MASTER_SYSTEM_TESTS; do
            TOTAL_TESTS=$((TOTAL_TESTS + 1))
            if run_test "$test" "system" "true"; then
                PASSED_TESTS=$((PASSED_TESTS + 1))
            else
                FAILED_TESTS=$((FAILED_TESTS + 1))
            fi
        done
    fi
fi

# 运行 Worker 模块测试
if [ -z "$RUN_MODULE" ] || [ "$RUN_MODULE" = "worker" ]; then
    echo ""
    echo "=========================================="
    echo "Worker 模块测试"
    echo "=========================================="
    reset_workers_list

    # 单元测试
    if [ "$RUN_UNIT" = "true" ]; then
        for test in $WORKER_UNIT_TESTS; do
            TOTAL_TESTS=$((TOTAL_TESTS + 1))
            if run_test "$test" "unit"; then
                PASSED_TESTS=$((PASSED_TESTS + 1))
            else
                FAILED_TESTS=$((FAILED_TESTS + 1))
            fi
        done
    fi
    
    # 集成测试
    if [ "$RUN_INTEGRATION" = "true" ]; then
        for test in $WORKER_INTEGRATION_TESTS; do
            TOTAL_TESTS=$((TOTAL_TESTS + 1))
            if run_test "$test" "integration"; then
                PASSED_TESTS=$((PASSED_TESTS + 1))
            else
                FAILED_TESTS=$((FAILED_TESTS + 1))
            fi
        done
    fi
fi

# 运行 Bellhop 模块测试
if [ -z "$RUN_MODULE" ] || [ "$RUN_MODULE" = "bellhop" ]; then
    echo ""
    echo "=========================================="
    echo "Bellhop 模块测试"
    echo "=========================================="
    
    # Bellhop 单元测试
    if [ "$RUN_UNIT" = "true" ]; then
        for test in dcp_bellhop_interface_test dcp_bellhop_params_test; do
            TOTAL_TESTS=$((TOTAL_TESTS + 1))
            if run_test "$test" "unit"; then
                PASSED_TESTS=$((PASSED_TESTS + 1))
            else
                FAILED_TESTS=$((FAILED_TESTS + 1))
            fi
        done
    fi
    
    # Bellhop 集成测试
    if [ "$RUN_INTEGRATION" = "true" ]; then
        for test in dcp_bellhop_calculation_test dcp_bellhop_shard_merge_equiv_test; do
            TOTAL_TESTS=$((TOTAL_TESTS + 1))
            if run_test "$test" "integration"; then
                PASSED_TESTS=$((PASSED_TESTS + 1))
            else
                FAILED_TESTS=$((FAILED_TESTS + 1))
            fi
        done
    fi
    
    # Bellhop 系统测试
    if [ "$RUN_SYSTEM" = "true" ]; then
        TOTAL_TESTS=$((TOTAL_TESTS + 1))
        if run_test "dcp_bellhop_e2e_test" "system"; then
            PASSED_TESTS=$((PASSED_TESTS + 1))
        else
            FAILED_TESTS=$((FAILED_TESTS + 1))
        fi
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

if [ "$COVERAGE" = "true" ]; then
    echo ""
    echo -e "${YELLOW}生成覆盖率报告...${NC}"
    
    COVERAGE_DIR="${BUILD_DIR}/coverage"
    mkdir -p "$COVERAGE_DIR"
    
    # 检查 lcov 是否可用
    if command -v lcov &> /dev/null; then
        # 收集覆盖率数据
        lcov --capture --directory "${BUILD_DIR}" --output-file "${COVERAGE_DIR}/coverage.info" 2>/dev/null || true
        
        # 过滤掉系统头文件和测试代码
        if [ -f "${COVERAGE_DIR}/coverage.info" ]; then
            lcov --remove "${COVERAGE_DIR}/coverage.info" '/usr/*' '*/test/*' --output-file "${COVERAGE_DIR}/coverage.filtered.info" 2>/dev/null || true
            
            # 生成 HTML 报告
            if command -v genhtml &> /dev/null; then
                genhtml "${COVERAGE_DIR}/coverage.filtered.info" --output-directory "${COVERAGE_DIR}/html" 2>/dev/null || true
                echo -e "${GREEN}覆盖率报告已生成: ${COVERAGE_DIR}/html/index.html${NC}"
            else
                echo -e "${YELLOW}genhtml 未安装，跳过 HTML 报告生成${NC}"
                echo -e "覆盖率数据文件: ${COVERAGE_DIR}/coverage.filtered.info"
            fi
        else
            echo -e "${YELLOW}未能生成覆盖率数据文件${NC}"
        fi
    else
        echo -e "${YELLOW}lcov 未安装，无法生成覆盖率报告${NC}"
        echo "安装方法: sudo apt-get install lcov"
    fi
fi

# HTTP 端到端冒烟测试（可选）
if [ "$RUN_HTTP_E2E" = "true" ]; then
    echo ""
    echo "=========================================="
    echo "HTTP 端到端冒烟测试"
    echo "=========================================="
    HTTP_SMOKE_SCRIPT="${PROJECT_ROOT}/bin/http_smoke.sh"
    if [ -x "$HTTP_SMOKE_SCRIPT" ]; then
        TOTAL_TESTS=$((TOTAL_TESTS + 1))
        if "$HTTP_SMOKE_SCRIPT" debug; then
            PASSED_TESTS=$((PASSED_TESTS + 1))
            echo -e "${GREEN}✓ HTTP smoke 通过${NC}"
        else
            FAILED_TESTS=$((FAILED_TESTS + 1))
            echo -e "${RED}✗ HTTP smoke 失败${NC}"
        fi
    else
        echo -e "${YELLOW}跳过: ${HTTP_SMOKE_SCRIPT} 不存在或不可执行${NC}"
    fi
fi

echo "=========================================="

# 返回退出码
if [ $FAILED_TESTS -gt 0 ]; then
    exit 1
else
    exit 0
fi

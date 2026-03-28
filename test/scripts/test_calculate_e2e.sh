#!/usr/bin/env bash
#
# Calculate API 端到端测试脚本
# 自动启动 Master 和 Worker，加载 Bellhop 插件，调用 Calculate API 进行计算测试
#
# 使用方法: ./test_calculate_e2e.sh [选项]
#
# 选项:
#   -m, --mode MODE       构建模式 (debug|release，默认: debug)
#   -p, --port PORT       Master 端口 (默认: 8710)
#   -w, --worker-port PORT Worker 端口 (默认: 8720)
#   -t, --timeout SECONDS 总超时时间 (默认: 120)
#   --help                显示帮助信息
#
set -euo pipefail

# 默认配置
MODE="debug"
MASTER_PORT="8710"
WORKER_PORT="8720"
TIMEOUT=120

# 颜色输出
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# 脚本目录
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

# 进程 PID
MASTER_PID=""
WORKER_PID=""

# 显示帮助
show_help() {
    head -16 "$0" | tail -15 | sed 's/^# //'
    exit 0
}

# 解析命令行参数
while [[ $# -gt 0 ]]; do
    case $1 in
        -m|--mode)
            MODE="$2"
            shift 2
            ;;
        -p|--port)
            MASTER_PORT="$2"
            shift 2
            ;;
        -w|--worker-port)
            WORKER_PORT="$2"
            shift 2
            ;;
        -t|--timeout)
            TIMEOUT="$2"
            shift 2
            ;;
        --help)
            show_help
            ;;
        *)
            echo -e "${RED}未知参数: $1${NC}"
            exit 1
            ;;
    esac
done

# 验证模式
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"
case "${MODE}" in
    debug|release) ;;
    *)
        echo -e "${RED}错误: 无效的构建模式 '${MODE}'，请使用 debug 或 release${NC}"
        exit 1
        ;;
esac

# 构建目录
BUILD_DIR="${ROOT_DIR}/build/${MODE}"

# 检查依赖
check_dependencies() {
    local missing=()
    
    if ! command -v curl &> /dev/null; then
        missing+=("curl")
    fi
    
    if ! command -v jq &> /dev/null; then
        missing+=("jq")
    fi
    
    if [ ${#missing[@]} -gt 0 ]; then
        echo -e "${RED}错误: 缺少依赖工具: ${missing[*]}${NC}"
        echo "请安装后重试:"
        echo "  Ubuntu/Debian: sudo apt install ${missing[*]}"
        echo "  CentOS/RHEL:   sudo yum install ${missing[*]}"
        exit 1
    fi
}

# 检查二进制文件
check_binaries() {
    if [[ ! -x "${BUILD_DIR}/src/master/dcp_master" ]]; then
        echo -e "${RED}错误: Master 二进制文件不存在: ${BUILD_DIR}/src/master/dcp_master${NC}"
        echo "请先运行: bin/build.sh ${MODE}"
        exit 1
    fi
    
    if [[ ! -x "${BUILD_DIR}/src/worker/dcp_worker" ]]; then
        echo -e "${RED}错误: Worker 二进制文件不存在: ${BUILD_DIR}/src/worker/dcp_worker${NC}"
        echo "请先运行: bin/build.sh ${MODE}"
        exit 1
    fi
    
    if [[ ! -x "${BUILD_DIR}/plugins/bellhop/bin/dcp_plugin_bellhop" ]]; then
        echo -e "${RED}错误: Bellhop 插件不存在: ${BUILD_DIR}/plugins/bellhop/bin/dcp_plugin_bellhop${NC}"
        echo "请先运行: bin/build.sh ${MODE}"
        exit 1
    fi

    if [[ ! -f "${BUILD_DIR}/plugins/bellhop/plugin.yaml" ]]; then
        echo -e "${RED}错误: Bellhop 插件 manifest 不存在: ${BUILD_DIR}/plugins/bellhop/plugin.yaml${NC}"
        echo "请先运行: bin/build.sh ${MODE}"
        exit 1
    fi
}

# 清理函数
cleanup() {
    local exit_code=$?
    
    echo -e "${BLUE}清理进程...${NC}"
    
    if [[ -n "${WORKER_PID}" ]] && kill -0 "${WORKER_PID}" >/dev/null 2>&1; then
        kill "${WORKER_PID}" >/dev/null 2>&1 || true
        wait "${WORKER_PID}" >/dev/null 2>&1 || true
    fi
    
    if [[ -n "${MASTER_PID}" ]] && kill -0 "${MASTER_PID}" >/dev/null 2>&1; then
        kill "${MASTER_PID}" >/dev/null 2>&1 || true
        wait "${MASTER_PID}" >/dev/null 2>&1 || true
    fi
    
    exit $exit_code
}
trap cleanup EXIT

# 启动 Master
start_master() {
    echo -e "${BLUE}[1/10] 启动 Master (端口 ${MASTER_PORT})...${NC}"
    
    local master_bin="${BUILD_DIR}/src/master/dcp_master"
    local master_log="/tmp/dcp_master_calculate_test.log"
    
    "${master_bin}" --port="${MASTER_PORT}" > "${master_log}" 2>&1 &
    MASTER_PID=$!
    
    # 等待 Master 就绪
    local ready=0
    for _ in $(seq 1 50); do
        if curl -s -o /dev/null "http://127.0.0.1:${MASTER_PORT}/api/v1/algorithms" 2>/dev/null; then
            ready=1
            break
        fi
        sleep 0.1
    done
    
    if [[ "${ready}" != "1" ]]; then
        echo -e "${RED}错误: Master 启动超时${NC}"
        echo "Master 日志:"
        sed -n '1,50p' "${master_log}" >&2 || true
        exit 1
    fi
    
    echo -e "${GREEN}[2/10] Master 已就绪${NC}"
}

# 启动 Worker
start_worker() {
    echo -e "${BLUE}[3/10] 启动 Worker (端口 ${WORKER_PORT})，加载 Bellhop 插件...${NC}"
    
    local worker_bin="${BUILD_DIR}/src/worker/dcp_worker"
    local plugin_dir="${BUILD_DIR}/plugins/bellhop"
    local worker_log="/tmp/dcp_worker_calculate_test.log"
    
    "${worker_bin}" \
        --master_endpoint="127.0.0.1:${MASTER_PORT}" \
        --worker_endpoint="127.0.0.1:${WORKER_PORT}" \
        --plugin_dir="${plugin_dir}" \
        --output_dir="${ROOT_DIR}/outputs" \
        > "${worker_log}" 2>&1 &
    WORKER_PID=$!
    
    # 等待 Worker 注册（检查 algorithms 列表是否包含 bellhop-tl）
    local ready=0
    for _ in $(seq 1 50); do
        local resp
        resp=$(curl -s "http://127.0.0.1:${MASTER_PORT}/api/v1/algorithms" 2>/dev/null || echo "{}")
        if echo "${resp}" | grep -q "bellhop-tl"; then
            ready=1
            break
        fi
        sleep 0.1
    done
    
    if [[ "${ready}" != "1" ]]; then
        echo -e "${RED}错误: Worker 注册超时${NC}"
        echo "Worker 日志:"
        sed -n '1,50p' "${worker_log}" >&2 || true
        exit 1
    fi
    
    echo -e "${GREEN}[4/10] Worker 已注册，插件已加载${NC}"
}

# 发送 Calculate 请求
send_calculate_request() {
    echo -e "${BLUE}[5/10] 发送 Calculate 请求...${NC}"
    
    local url="http://127.0.0.1:${MASTER_PORT}/api/v1/jobs/calculate"
    
    # 简化的 Bellhop 配置（减少计算时间）
    local input_payload='{"freq":100,"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[50.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]},"interpType":"cLinear","AttnUnit":"dB/lambda","Thorp":false,"Dim2":{"C2D":[],"Distance":[]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]},"is_outpres":false}'
    
    # 构建 Calculate 请求体
    local request_body
    request_body=$(echo "{}" | jq --arg payload "$input_payload" '.algorithm = "bellhop-tl" | .input_payload = $payload')
    
    local response
    response=$(curl -s -w "\n%{http_code}" -X POST "${url}" \
        -H "Content-Type: application/json" \
        -d "${request_body}")
    
    local http_code=$(echo "$response" | tail -1)
    local body=$(echo "$response" | sed '$d')
    
    if [ "$http_code" != "200" ]; then
        echo -e "${RED}错误: Calculate 请求失败，HTTP ${http_code}${NC}"
        echo "$body" | jq '.' 2>/dev/null || echo "$body"
        exit 1
    fi
    
    # 提取 job_id 和 status
    JOB_ID=$(echo "$body" | jq -r '.job_id // .data.job_id // .jobId // .data.jobId // empty')
    JOB_STATUS=$(echo "$body" | jq -r '.status // .data.status // "UNKNOWN"')
    RESULT_REF=$(echo "$body" | jq -r '.result_ref // .data.result_ref // .resultRef // .data.resultRef // empty')
    
    # 检查是否同步完成（单分片快速路径）
    if [ "${JOB_STATUS}" = "SUCCESS" ]; then
        echo -e "${GREEN}[6/10] Calculate 同步完成（单分片快速路径）${NC}"
        if [ -n "$RESULT_REF" ] && [ "$RESULT_REF" != "null" ]; then
            echo "  Result Ref: ${RESULT_REF}"
        fi
        if [ -n "$JOB_ID" ] && [ "$JOB_ID" != "null" ]; then
            echo "  Job ID: ${JOB_ID}"
        fi
        return 0
    fi
    
    if [ -z "$JOB_ID" ] || [ "$JOB_ID" = "null" ]; then
        echo -e "${RED}错误: 无法获取 job_id${NC}"
        echo "$body" | jq '.'
        exit 1
    fi
    
    echo -e "${GREEN}[6/10] 任务已提交${NC}"
    echo "  Job ID: ${JOB_ID}"
    echo "  初始状态: ${JOB_STATUS}"
}

# 等待任务完成
wait_for_completion() {
    # 如果状态已经是 SUCCESS，跳过等待
    if [ "${JOB_STATUS}" = "SUCCESS" ]; then
        echo -e "${GREEN}[7/10] 任务已完成（同步返回）${NC}"
        return 0
    fi
    
    # 如果已经有结果引用且没有 job_id，跳过等待
    if [ -n "$RESULT_REF" ] && [ "$RESULT_REF" != "null" ] && [ -z "$JOB_ID" ]; then
        echo -e "${GREEN}[7/10] 任务已完成（同步返回）${NC}"
        return 0
    fi
    
    echo -e "${BLUE}[7/10] 等待任务完成...${NC}"
    
    local start_time=$(date +%s)
    
    while true; do
        local current_time=$(date +%s)
        local elapsed=$((current_time - start_time))
        
        if [ $elapsed -gt $TIMEOUT ]; then
            echo -e "${RED}错误: 任务超时 (${TIMEOUT}秒)${NC}"
            exit 1
        fi
        
        local url="http://127.0.0.1:${MASTER_PORT}/api/v1/jobs/status?job_id=${JOB_ID}"
        local response
        response=$(curl -s "${url}")
        
        local status
        status=$(echo "$response" | jq -r '.status // .data.status // "UNKNOWN"')
        local progress
        progress=$(echo "$response" | jq -r '.progress // .data.progress // 0')
        
        echo -ne "\r${YELLOW}状态: ${status} | 进度: ${progress}% | 等待: ${elapsed}s${NC}  "
        
        case $status in
            SUCCESS)
                echo ""
                echo -e "${GREEN}[8/10] 任务完成: SUCCESS${NC}"
                RESULT_REF=$(echo "$response" | jq -r '.result_ref // .data.result_ref // .resultRef // .data.resultRef // empty')
                return 0
                ;;
            FAILED|REJECTED)
                echo ""
                echo -e "${RED}错误: 任务失败: ${status}${NC}"
                echo "$response" | jq '.'
                exit 1
                ;;
            *)
                sleep 1
                ;;
        esac
    done
}

# 验证结果
verify_result() {
    echo -e "${BLUE}[9/10] 验证结果...${NC}"
    
    if [ -z "$RESULT_REF" ] || [ "$RESULT_REF" = "null" ]; then
        echo -e "${YELLOW}警告: 未找到结果文件路径${NC}"
        return 1
    fi
    
    echo "  结果文件: ${RESULT_REF}"
    
    if [ ! -f "$RESULT_REF" ]; then
        echo -e "${RED}错误: 结果文件不存在: ${RESULT_REF}${NC}"
        exit 1
    fi
    
    # 检查文件大小
    local file_size
    file_size=$(stat -c%s "$RESULT_REF" 2>/dev/null || stat -f%z "$RESULT_REF" 2>/dev/null)
    
    if [ "$file_size" -lt 100 ]; then
        echo -e "${RED}错误: 结果文件过小 (${file_size} bytes)${NC}"
        exit 1
    fi
    
    echo -e "${GREEN}  结果文件大小: ${file_size} bytes${NC}"
    
    # 显示结果摘要
    echo ""
    echo -e "${BLUE}=== 结果摘要 ===${NC}"
    if file "$RESULT_REF" | grep -q "JSON"; then
        jq '{
            taskId: .taskId,
            status: .status,
            tlList: [.tlList[]? | {
                freq: .freq,
                source_count: (((.tl // {}).sz // []) | length),
                depth_count: (((.tl // {}).rz // []) | length),
                range_count: (((.tl // {}).rr // []) | length)
            }]
        }' "$RESULT_REF" 2>/dev/null || head -20 "$RESULT_REF"
    else
        echo "文件前 20 行:"
        head -20 "$RESULT_REF"
    fi
    
    return 0
}

# 主函数
main() {
    echo -e "${BLUE}======================================${NC}"
    echo -e "${BLUE}  Calculate API 端到端测试${NC}"
    echo -e "${BLUE}======================================${NC}"
    echo ""
    echo "构建模式: ${MODE}"
    echo "构建目录: ${BUILD_DIR}"
    echo "Master 端口: ${MASTER_PORT}"
    echo "Worker 端口: ${WORKER_PORT}"
    echo "超时时间: ${TIMEOUT}s"
    echo ""
    
    # 检查依赖
    check_dependencies
    
    # 检查二进制文件
    check_binaries
    
    # 启动 Master
    start_master
    
    # 启动 Worker
    start_worker
    
    # 发送 Calculate 请求
    send_calculate_request
    
    # 等待完成
    wait_for_completion
    
    # 验证结果
    verify_result
    
    echo ""
    echo -e "${GREEN}[10/10] 所有测试通过!${NC}"
    echo ""
    echo -e "${GREEN}======================================${NC}"
    echo -e "${GREEN}  Calculate 端到端测试成功!${NC}"
    echo -e "${GREEN}======================================${NC}"
}

# 全局变量
JOB_ID=""
JOB_STATUS=""
RESULT_REF=""

main "$@"

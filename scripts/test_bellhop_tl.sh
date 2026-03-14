#!/bin/bash
#
# bellhop 传播损失端到端测试脚本 (Bash 版本)
# 使用方法: ./test_bellhop_tl.sh [选项]
#
# 选项:
#   -h, --host HOST       Master 服务地址 (默认: 127.0.0.1)
#   -p, --port PORT       Master 服务端口 (默认: 8710)
#   -c, --config FILE     配置文件路径 (默认: config_example.json)
#   -o, --output DIR      输出目录 (默认: ./output)
#   -w, --wait SECONDS    轮询等待间隔 (默认: 2)
#   -t, --timeout SECONDS 总超时时间 (默认: 120)
#   --help                显示帮助信息
#

set -e

# 默认配置
HOST="127.0.0.1"
PORT="8710"
CONFIG_FILE=""
OUTPUT_DIR="./output"
WAIT_INTERVAL=0.01
TIMEOUT=120

# 颜色输出
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m' # No Color

# 脚本目录
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# 默认配置文件（可读性好的 bellhop 配置）
DEFAULT_CONFIG="${SCRIPT_DIR}/bellhop_config.json"

# 显示帮助
show_help() {
    head -15 "$0" | tail -14 | sed 's/^# //'
    exit 0
}

# 解析命令行参数
while [[ $# -gt 0 ]]; do
    case $1 in
        -h|--host)
            HOST="$2"
            shift 2
            ;;
        -p|--port)
            PORT="$2"
            shift 2
            ;;
        -c|--config)
            CONFIG_FILE="$2"
            shift 2
            ;;
        -o|--output)
            OUTPUT_DIR="$2"
            shift 2
            ;;
        -w|--wait)
            WAIT_INTERVAL="$2"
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

# 检查服务是否可用（使用 /api/v1/algorithms，/jobs 路径不存在）
check_service() {
    local url="http://${HOST}:${PORT}/api/v1/algorithms"
    if ! curl -s --connect-timeout 5 "${url}" > /dev/null 2>&1; then
        echo -e "${RED}错误: 无法连接到 Master 服务: ${HOST}:${PORT}${NC}"
        echo "请确保服务已启动:"
        echo "  1. 启动 Master: ./dcp_master --port ${PORT}"
        echo "  2. 启动 Worker:  ./dcp_worker --master ${HOST}:${PORT}"
        exit 1
    fi
}

# 全局变量存储 jobId
JOB_ID=""

# 提交任务
submit_job() {
    local config_data="$1"
    local url="http://${HOST}:${PORT}/api/v1/jobs/submit"
    
    echo -e "${BLUE}正在提交任务...${NC}"
    
    # 构建 API 请求格式：algorithm 与 input_payload 必填
    local request_body
    request_body=$(echo "{}" | jq --arg payload "$config_data" '.algorithm = "bellhop-tl" | .input_payload = $payload')
    
    local response
    response=$(curl -s -w "\n%{http_code}" -X POST "${url}" \
        -H "Content-Type: application/json" \
        -d "${request_body}")
    
    local http_code=$(echo "$response" | tail -1)
    local body=$(echo "$response" | sed '$d')
    
    if [ "$http_code" != "200" ]; then
        echo -e "${RED}提交失败: HTTP ${http_code}${NC}"
        echo "$body" | jq '.' 2>/dev/null || echo "$body"
        exit 1
    fi
    
    # 提取 jobId (支持 job_id 和 jobId 两种格式)
    JOB_ID=$(echo "$body" | jq -r '.job_id // .data.job_id // .jobId // .data.jobId // empty')
    
    if [ -z "$JOB_ID" ] || [ "$JOB_ID" = "null" ]; then
        echo -e "${RED}错误: 无法获取 jobId${NC}"
        echo "$body" | jq '.'
        exit 1
    fi
    
    echo -e "${GREEN}任务已提交${NC}"
    echo "  Job ID: ${JOB_ID}"
}

# 查询任务状态
query_job() {
    local job_id="$1"
    local url="http://${HOST}:${PORT}/api/v1/jobs/status?job_id=${job_id}"
    
    curl -s "${url}"
}

# 等待任务完成
wait_for_completion() {
    local job_id="$1"
    local start_time=$(date +%s%N)
    
    echo -e "${BLUE}等待任务完成...${NC}"
    
    while true; do
        local current_time=$(date +%s%N)
        local elapsed=$(( (current_time - start_time) / 1000000 ))
        
        if [ $elapsed -gt $((TIMEOUT * 1000)) ]; then
            echo -e "${RED}错误: 任务超时 (${TIMEOUT}秒)${NC}"
            exit 1
        fi
        
        local response=$(query_job "$job_id")
        local status=$(echo "$response" | jq -r '.status // .data.status // "UNKNOWN"')
        local progress=$(echo "$response" | jq -r '.progress // .data.progress // 0')
        
        echo -ne "\r${YELLOW}状态: ${status} | 进度: ${progress}% | 等待: ${elapsed}ms${NC}  "
        
        case $status in
            SUCCESS)
                echo ""
                echo -e "${GREEN}任务完成!${NC}"
                return 0
                ;;
            FAILED|REJECTED)
                echo ""
                echo -e "${RED}任务失败: ${status}${NC}"
                echo "$response" | jq '.'
                exit 1
                ;;
            *)
                sleep $WAIT_INTERVAL
                ;;
        esac
    done
}

# 获取结果
get_result() {
    local job_id="$1"
    
    local response=$(query_job "$job_id")
    local result_ref=$(echo "$response" | jq -r '.result_ref // .data.result_ref // .resultRef // .data.resultRef // empty')
    
    if [ -z "$result_ref" ] || [ "$result_ref" = "null" ]; then
        echo -e "${YELLOW}警告: 未找到结果文件路径${NC}"
        return 1
    fi
    
    echo -e "${GREEN}结果文件: ${result_ref}${NC}"
    
    # 创建输出目录
    mkdir -p "$OUTPUT_DIR"
    
    # 复制结果文件
    if [ -f "$result_ref" ]; then
        local output_file="${OUTPUT_DIR}/result_${job_id}.json"
        cp "$result_ref" "$output_file"
        echo -e "${GREEN}结果已保存: ${output_file}${NC}"
        
        # 显示结果摘要（使用 tlList，顶层 tl 已废弃）
        echo ""
        echo -e "${BLUE}=== 结果摘要 ===${NC}"
        jq '{
            taskId: .taskId,
            status: .status,
            tlList: [.tlList[]? | {
                freq: .freq,
                source_count: (((.tl // {}).sz // []) | length),
                depth_count: (((.tl // {}).rz // []) | length),
                range_count: (((.tl // {}).rr // []) | length)
            }]
        }' "$output_file"
    else
        echo -e "${RED}错误: 结果文件不存在: ${result_ref}${NC}"
        return 1
    fi
}

# 主函数
main() {
    echo -e "${BLUE}======================================${NC}"
    echo -e "${BLUE}  bellhop 传播损失端到端测试${NC}"
    echo -e "${BLUE}======================================${NC}"
    echo ""
    
    # 检查依赖
    check_dependencies
    
    # 检查服务
    check_service
    
    # 确定配置文件
    if [ -z "$CONFIG_FILE" ]; then
        CONFIG_FILE="$DEFAULT_CONFIG"
    fi
    
    if [ ! -f "$CONFIG_FILE" ]; then
        echo -e "${RED}错误: 配置文件不存在: ${CONFIG_FILE}${NC}"
        echo -e "${YELLOW}提示: 请使用 bellhop_config.json 或指定配置文件${NC}"
        exit 1
    fi
    
    echo -e "${BLUE}配置文件: ${CONFIG_FILE}${NC}"
    echo -e "${BLUE}服务地址: ${HOST}:${PORT}${NC}"
    echo ""
    
    # 读取配置并压缩为单行 JSON
    local config_data=$(cat "$CONFIG_FILE" | jq -c '.')
    
    # 提交任务
    submit_job "$config_data"
    
    # 等待完成
    wait_for_completion "$JOB_ID"
    
    # 获取结果
    get_result "$JOB_ID"
    
    echo ""
    echo -e "${GREEN}测试完成!${NC}"
}

main "$@"

#!/bin/bash
#
# Licensed to the Apache Software Foundation (ASF) under one
# or more contributor license agreements.  See the NOTICE file
# distributed with this work for additional information
# regarding copyright ownership.  The ASF licenses this file
# to you under the Apache License, Version 2.0 (the
# "License"); you may not use this file except in compliance
# with the License.  You may obtain a copy of the License at
#
#   http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing,
# software distributed under the License is distributed on an
# "AS IS" BASIS, WITHOUT WARRANTIES OR CONDITIONS OF ANY
# KIND, either express or implied.  See the License for the
# specific language governing permissions and limitations
# under the License.
#
# DCP 集群启动脚本
# 启动 1 个 Manager + N 个 Worker

set -e

# 脚本目录
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
DEPLOY_DIR="$PROJECT_ROOT/deploy"

# 默认配置文件
CONFIG_FILE="${CONFIG_FILE:-$SCRIPT_DIR/cluster.conf}"

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
NC='\033[0m'

# PID 文件目录
PID_DIR="$DEPLOY_DIR/pids"
LOG_DIR="$DEPLOY_DIR/logs"

# 解析配置文件
parse_config() {
    # Manager 配置
    MANAGER_HOST=$(grep -E "^host\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    MANAGER_HTTP_PORT=$(grep -E "^http_port\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    MANAGER_RPC_PORT=$(grep -E "^rpc_port\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    MANAGER_DATA_DIR=$(grep -E "^data_dir\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    MANAGER_STORE_TYPE=$(grep -E "^store_type\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    
    # Worker 默认配置
    WORKER_COUNT=$(grep -E "^count\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    BASE_HTTP_PORT=$(grep -E "^base_http_port\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    BASE_RPC_PORT=$(grep -E "^base_rpc_port\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    WORKER_SLOTS=$(grep -E "^slots\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    HEARTBEAT_INTERVAL=$(grep -E "^heartbeat_interval\s*=" "$CONFIG_FILE" | head -1 | cut -d'=' -f2 | tr -d ' ')
    
    # 默认值
    MANAGER_HOST=${MANAGER_HOST:-127.0.0.1}
    MANAGER_HTTP_PORT=${MANAGER_HTTP_PORT:-8710}
    MANAGER_RPC_PORT=${MANAGER_RPC_PORT:-50051}
    MANAGER_DATA_DIR=${MANAGER_DATA_DIR:-/var/lib/dcp/manager}
    MANAGER_STORE_TYPE=${MANAGER_STORE_TYPE:-memory}
    WORKER_COUNT=${WORKER_COUNT:-3}
    BASE_HTTP_PORT=${BASE_HTTP_PORT:-8711}
    BASE_RPC_PORT=${BASE_RPC_PORT:-50052}
    WORKER_SLOTS=${WORKER_SLOTS:-4}
    HEARTBEAT_INTERVAL=${HEARTBEAT_INTERVAL:-5}
}

# 创建必要目录
setup_dirs() {
    mkdir -p "$PID_DIR"
    mkdir -p "$LOG_DIR"
    mkdir -p "$MANAGER_DATA_DIR"
}

# 检查端口是否被占用
check_port() {
    local port=$1
    if lsof -i :$port > /dev/null 2>&1; then
        return 1
    fi
    return 0
}

# 启动 Manager
start_manager() {
    echo -e "${GREEN}[Manager] 正在启动...${NC}"
    
    # 检查端口
    if ! check_port $MANAGER_HTTP_PORT; then
        echo -e "${RED}[Manager] 端口 $MANAGER_HTTP_PORT 已被占用${NC}"
        exit 1
    fi
    
    # 查找可执行文件
    local manager_bin="$PROJECT_ROOT/output/bin/dcp_manager"
    if [ ! -f "$manager_bin" ]; then
        manager_bin="$PROJECT_ROOT/build/bin/dcp_manager"
    fi
    if [ ! -f "$manager_bin" ]; then
        echo -e "${RED}[Manager] 找不到可执行文件 dcp_manager${NC}"
        echo "请先编译项目: cd $PROJECT_ROOT && cmake --build build"
        exit 1
    fi
    
    # 设置环境变量
    export DCP_MANAGER_HTTP_ADDR="$MANAGER_HOST:$MANAGER_HTTP_PORT"
    export DCP_MANAGER_RPC_ADDR="$MANAGER_HOST:$MANAGER_RPC_PORT"
    export DCP_MANAGER_DATA_DIR="$MANAGER_DATA_DIR"
    export DCP_MANAGER_STORE_TYPE="$MANAGER_STORE_TYPE"
    export DCP_DB_PATH="$MANAGER_DATA_DIR/dcp.db"
    
    # 启动 Manager
    nohup "$manager_bin" > "$LOG_DIR/manager.log" 2>&1 &
    local pid=$!
    echo $pid > "$PID_DIR/manager.pid"
    
    sleep 2
    
    # 检查是否启动成功
    if kill -0 $pid 2>/dev/null; then
        echo -e "${GREEN}[Manager] 启动成功 (PID: $pid)${NC}"
        echo "  HTTP: http://$MANAGER_HOST:$MANAGER_HTTP_PORT"
        echo "  RPC: $MANAGER_HOST:$MANAGER_RPC_PORT"
        echo "  日志: $LOG_DIR/manager.log"
    else
        echo -e "${RED}[Manager] 启动失败，请检查日志: $LOG_DIR/manager.log${NC}"
        exit 1
    fi
}

# 启动 Worker
start_workers() {
    echo ""
    echo -e "${GREEN}[Worker] 正在启动 $WORKER_COUNT 个 Worker...${NC}"
    
    # 查找可执行文件
    local worker_bin="$PROJECT_ROOT/output/bin/dcp_worker"
    if [ ! -f "$worker_bin" ]; then
        worker_bin="$PROJECT_ROOT/build/bin/dcp_worker"
    fi
    if [ ! -f "$worker_bin" ]; then
        echo -e "${YELLOW}[Worker] 找不到可执行文件 dcp_worker，跳过 Worker 启动${NC}"
        return
    fi
    
    for i in $(seq 1 $WORKER_COUNT); do
        local http_port=$((BASE_HTTP_PORT + i - 1))
        local rpc_port=$((BASE_RPC_PORT + i - 1))
        local worker_id="worker-$i"
        
        # 检查端口
        if ! check_port $http_port; then
            echo -e "${YELLOW}[$worker_id] 端口 $http_port 已被占用，跳过${NC}"
            continue
        fi
        
        # 读取单独配置
        local slots=$WORKER_SLOTS
        local labels=""
        if grep -q "^\[$worker_id\]" "$CONFIG_FILE"; then
            local section_config=$(sed -n "/^\[$worker_id\]/,/^\[/p" "$CONFIG_FILE")
            slots=$(echo "$section_config" | grep -E "^slots\s*=" | cut -d'=' -f2 | tr -d ' ')
            labels=$(echo "$section_config" | grep -E "^labels\s*=" | cut -d'=' -f2 | tr -d ' ')
        fi
        slots=${slots:-$WORKER_SLOTS}
        
        # 设置环境变量
        export DCP_WORKER_ID="$worker_id"
        export DCP_WORKER_HTTP_ADDR="127.0.0.1:$http_port"
        export DCP_WORKER_RPC_ADDR="127.0.0.1:$rpc_port"
        export DCP_MANAGER_RPC_ADDR="$MANAGER_HOST:$MANAGER_RPC_PORT"
        export DCP_WORKER_SLOTS="$slots"
        export DCP_WORKER_LABELS="$labels"
        export DCP_HEARTBEAT_INTERVAL="$HEARTBEAT_INTERVAL"
        
        # 启动 Worker
        nohup "$worker_bin" > "$LOG_DIR/$worker_id.log" 2>&1 &
        local pid=$!
        echo $pid > "$PID_DIR/$worker_id.pid"
        
        sleep 0.5
        
        if kill -0 $pid 2>/dev/null; then
            echo -e "${GREEN}[$worker_id] 启动成功 (PID: $pid, slots: $slots)${NC}"
        else
            echo -e "${RED}[$worker_id] 启动失败，请检查日志: $LOG_DIR/$worker_id.log${NC}"
        fi
    done
}

# 使用帮助
usage() {
    echo "用法: $0 [选项]"
    echo ""
    echo "选项:"
    echo "  -c, --config FILE  配置文件路径 (默认: scripts/deploy/cluster.conf)"
    echo "  -m, --manager      仅启动 Manager"
    echo "  -w, --workers      仅启动 Worker"
    echo "  -h, --help         显示帮助信息"
    echo ""
    echo "示例:"
    echo "  $0                          # 启动完整集群"
    echo "  $0 -m                       # 仅启动 Manager"
    echo "  $0 -c /path/to/cluster.conf # 使用自定义配置"
}

# 主函数
main() {
    local start_manager_only=false
    local start_workers_only=false
    
    while [[ $# -gt 0 ]]; do
        case $1 in
            -c|--config)
                CONFIG_FILE="$2"
                shift 2
                ;;
            -m|--manager)
                start_manager_only=true
                shift
                ;;
            -w|--workers)
                start_workers_only=true
                shift
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                echo "未知参数: $1"
                usage
                exit 1
                ;;
        esac
    done
    
    if [ ! -f "$CONFIG_FILE" ]; then
        echo -e "${RED}配置文件不存在: $CONFIG_FILE${NC}"
        exit 1
    fi
    
    echo "=== DCP 集群启动 ==="
    echo "配置文件: $CONFIG_FILE"
    echo ""
    
    parse_config
    setup_dirs
    
    if [ "$start_workers_only" = true ]; then
        start_workers
    elif [ "$start_manager_only" = true ]; then
        start_manager
    else
        start_manager
        start_workers
    fi
    
    echo ""
    echo "=== 启动完成 ==="
    echo "状态查看: $SCRIPT_DIR/status.sh"
    echo "停止集群: $SCRIPT_DIR/stop_cluster.sh"
}

main "$@"

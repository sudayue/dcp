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
# DCP 回滚脚本
# 回滚到之前的版本

set -e

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

# 默认配置
DEPLOY_ROOT="${DEPLOY_ROOT:-/opt/dcp}"
BACKUP_ROOT="${BACKUP_ROOT:-/opt/dcp/backup}"
CURRENT_LINK="$DEPLOY_ROOT/current"

# 检查 root 权限
check_root() {
    if [ "$(id -u)" -ne 0 ]; then
        echo -e "${RED}请使用 root 权限运行此脚本${NC}"
        echo "sudo $0 $@"
        exit 1
    fi
}

# 列出可用版本
list_versions() {
    echo -e "${BLUE}=== 可用版本 ===${NC}"
    echo ""
    
    # 当前版本
    if [ -L "$CURRENT_LINK" ]; then
        local current=$(readlink "$CURRENT_LINK" | xargs basename)
        echo -e "* ${GREEN}$current (当前)${NC}"
    fi
    
    # 备份版本
    if [ -d "$BACKUP_ROOT" ]; then
        echo ""
        echo "备份版本:"
        for backup in $(ls -t "$BACKUP_ROOT" 2>/dev/null); do
            echo "  - $backup"
        done
    fi
    
    # 其他安装版本
    echo ""
    echo "已安装版本:"
    for dir in "$DEPLOY_ROOT"/dcp-*; do
        if [ -d "$dir" ] && [ "$(basename "$dir")" != "$(readlink "$CURRENT_LINK" 2>/dev/null | xargs basename 2>/dev/null)" ]; then
            echo "  - $(basename "$dir")"
        fi
    done 2>/dev/null || true
    
    echo ""
}

# 回滚到指定版本
rollback_to() {
    local target_version="$1"
    local target_dir=""
    
    # 查找目标版本
    if [ -d "$DEPLOY_ROOT/$target_version" ]; then
        target_dir="$DEPLOY_ROOT/$target_version"
    elif [ -d "$BACKUP_ROOT/$target_version" ]; then
        # 从备份恢复
        echo -e "${BLUE}从备份恢复: $target_version${NC}"
        mv "$BACKUP_ROOT/$target_version" "$DEPLOY_ROOT/"
        target_dir="$DEPLOY_ROOT/$target_version"
    else
        echo -e "${RED}找不到版本: $target_version${NC}"
        echo "使用 '$0 -l' 查看可用版本"
        exit 1
    fi
    
    # 获取当前版本
    local current_version=""
    if [ -L "$CURRENT_LINK" ]; then
        current_version=$(readlink "$CURRENT_LINK" | xargs basename)
    fi
    
    echo -e "${GREEN}=== 回滚到 $target_version ===${NC}"
    echo ""
    echo "当前版本: ${current_version:-无}"
    echo "目标版本: $target_version"
    echo ""
    
    # 停止服务
    echo -e "${BLUE}停止服务...${NC}"
    if [ -f "$CURRENT_LINK/scripts/deploy/stop_cluster.sh" ]; then
        "$CURRENT_LINK/scripts/deploy/stop_cluster.sh" 2>/dev/null || true
    fi
    
    # 更新软链接
    echo -e "${BLUE}更新软链接...${NC}"
    ln -sfn "$target_dir" "$CURRENT_LINK"
    
    # 启动服务
    echo -e "${BLUE}启动服务...${NC}"
    if [ -f "$CURRENT_LINK/scripts/deploy/start_cluster.sh" ]; then
        "$CURRENT_LINK/scripts/deploy/start_cluster.sh" 2>/dev/null || true
    fi
    
    echo ""
    echo -e "${GREEN}=== 回滚完成 ===${NC}"
    echo "当前版本: $target_version"
    echo ""
}

# 回滚到上一个版本
rollback_previous() {
    echo -e "${GREEN}=== 回滚到上一版本 ===${NC}"
    echo ""
    
    # 获取当前版本
    if [ ! -L "$CURRENT_LINK" ]; then
        echo -e "${RED}没有当前版本，无法回滚${NC}"
        exit 1
    fi
    
    local current_version=$(readlink "$CURRENT_LINK" | xargs basename)
    
    # 查找上一版本（按时间排序的备份）
    local previous_version=""
    if [ -d "$BACKUP_ROOT" ]; then
        previous_version=$(ls -t "$BACKUP_ROOT" | head -1)
    fi
    
    if [ -z "$previous_version" ]; then
        # 查找其他安装版本
        for dir in "$DEPLOY_ROOT"/dcp-*; do
            if [ -d "$dir" ] && [ "$(basename "$dir")" != "$current_version" ]; then
                previous_version=$(basename "$dir")
                break
            fi
        done 2>/dev/null || true
    fi
    
    if [ -z "$previous_version" ]; then
        echo -e "${RED}找不到可回滚的版本${NC}"
        exit 1
    fi
    
    rollback_to "$previous_version"
}

# 使用帮助
usage() {
    echo "用法: $0 [选项] [版本]"
    echo ""
    echo "选项:"
    echo "  -l, --list       列出可用版本"
    echo "  -p, --previous   回滚到上一版本"
    echo "  -h, --help       显示帮助信息"
    echo ""
    echo "环境变量:"
    echo "  DEPLOY_ROOT    部署根目录 (默认: /opt/dcp)"
    echo "  BACKUP_ROOT    备份目录 (默认: /opt/dcp/backup)"
    echo ""
    echo "示例:"
    echo "  sudo $0 -l                    # 列出可用版本"
    echo "  sudo $0 -p                    # 回滚到上一版本"
    echo "  sudo $0 dcp-1.0.0-linux-x86_64  # 回滚到指定版本"
}

# 主函数
main() {
    local action=""
    local target_version=""
    
    while [[ $# -gt 0 ]]; do
        case $1 in
            -l|--list)
                action="list"
                shift
                ;;
            -p|--previous)
                action="previous"
                shift
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            *)
                target_version="$1"
                action="rollback"
                shift
                ;;
        esac
    done
    
    check_root
    
    case $action in
        list)
            list_versions
            ;;
        previous)
            rollback_previous
            ;;
        rollback)
            rollback_to "$target_version"
            ;;
        *)
            list_versions
            ;;
    esac
}

main "$@"

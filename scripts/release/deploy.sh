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
# DCP 部署脚本
# 部署发布包到目标环境

set -e

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

# 默认配置
DEPLOY_ROOT="${DEPLOY_ROOT:-/opt/dcp}"
DATA_ROOT="${DATA_ROOT:-/var/lib/dcp}"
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

# 部署发布包
deploy_package() {
    local pkg_file="$1"
    
    if [ ! -f "$pkg_file" ]; then
        echo -e "${RED}发布包不存在: $pkg_file${NC}"
        exit 1
    fi
    
    # 读取版本信息
    local pkg_name=$(basename "$pkg_file" .tar.gz)
    local version=$(echo "$pkg_name" | sed -E 's/dcp-([0-9]+\.[0-9]+\.[0-9]+(-[a-zA-Z0-9]+)?).*/\1/')
    
    echo -e "${GREEN}=== 部署 DCP $version ===${NC}"
    echo ""
    echo "发布包: $pkg_file"
    echo "部署目录: $DEPLOY_ROOT"
    echo "数据目录: $DATA_ROOT"
    echo ""
    
    # 创建目录
    mkdir -p "$DEPLOY_ROOT"
    mkdir -p "$DATA_ROOT/manager"
    mkdir -p "$BACKUP_ROOT"
    
    # 备份当前版本
    if [ -L "$CURRENT_LINK" ] && [ -d "$CURRENT_LINK" ]; then
        local old_version=$(readlink "$CURRENT_LINK" | xargs basename)
        local backup_time=$(date '+%Y%m%d_%H%M%S')
        echo -e "${BLUE}备份当前版本: $old_version${NC}"
        mv "$CURRENT_LINK" "$BACKUP_ROOT/${old_version}_${backup_time}"
    fi
    
    # 解压发布包
    local target_dir="$DEPLOY_ROOT/$pkg_name"
    echo -e "${BLUE}解压发布包...${NC}"
    rm -rf "$target_dir"
    tar -xzf "$pkg_file" -C "$DEPLOY_ROOT"
    
    # 创建软链接
    echo -e "${BLUE}更新软链接...${NC}"
    ln -sfn "$target_dir" "$CURRENT_LINK"
    
    # 创建数据目录软链接
    mkdir -p "$target_dir/data"
    ln -sfn "$DATA_ROOT/manager" "$target_dir/data/manager"
    
    # 设置权限
    chmod +x "$target_dir/bin"/*
    chmod +x "$target_dir/scripts"/*.sh 2>/dev/null || true
    
    echo ""
    echo -e "${GREEN}=== 部署完成 ===${NC}"
    echo "版本: $version"
    echo "安装路径: $target_dir"
    echo "当前版本链接: $CURRENT_LINK"
    echo ""
    echo "启动命令:"
    echo "  cd $CURRENT_LINK && ./scripts/deploy/start_cluster.sh"
}

# 使用帮助
usage() {
    echo "用法: $0 <发布包路径> [选项]"
    echo ""
    echo "参数:"
    echo "  发布包路径            要部署的 tar.gz 发布包"
    echo ""
    echo "环境变量:"
    echo "  DEPLOY_ROOT    部署根目录 (默认: /opt/dcp)"
    echo "  DATA_ROOT      数据根目录 (默认: /var/lib/dcp)"
    echo "  BACKUP_ROOT    备份目录 (默认: /opt/dcp/backup)"
    echo ""
    echo "示例:"
    echo "  sudo $0 /path/to/dcp-1.0.0-linux-x86_64.tar.gz"
    echo "  sudo DEPLOY_ROOT=/opt/mydcp $0 /path/to/dcp-1.0.0-linux-x86_64.tar.gz"
}

# 主函数
main() {
    if [ $# -lt 1 ]; then
        usage
        exit 1
    fi
    
    case $1 in
        -h|--help)
            usage
            exit 0
            ;;
        *)
            pkg_file="$1"
            ;;
    esac
    
    check_root
    deploy_package "$pkg_file"
}

main "$@"

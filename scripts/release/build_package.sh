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
# DCP 发布包构建脚本
# 构建可部署的发布包

set -e

# 脚本目录
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PROJECT_ROOT="$(cd "$SCRIPT_DIR/../.." && pwd)"
RELEASE_DIR="$PROJECT_ROOT/release"

# 颜色定义
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

# 读取版本信息
read_version() {
    local version_file="$SCRIPT_DIR/VERSION"
    if [ -f "$version_file" ]; then
        source "$version_file"
    fi
    VERSION="${VERSION:-1.0.0}"
    
    # 获取 git commit
    if command -v git &> /dev/null && [ -d "$PROJECT_ROOT/.git" ]; then
        GIT_COMMIT=$(git rev-parse --short HEAD 2>/dev/null || echo "unknown")
    else
        GIT_COMMIT="unknown"
    fi
}

# 检查编译产物
check_build_artifacts() {
    echo -e "${BLUE}检查编译产物...${NC}"
    
    local bin_dir="$PROJECT_ROOT/output/bin"
    if [ ! -d "$bin_dir" ]; then
        bin_dir="$PROJECT_ROOT/build/bin"
    fi
    
    if [ ! -f "$bin_dir/dcp_manager" ]; then
        echo -e "${RED}找不到 dcp_manager，请先编译项目${NC}"
        echo "执行: cd $PROJECT_ROOT && cmake --build build"
        exit 1
    fi
    
    if [ ! -f "$bin_dir/dcp_worker" ]; then
        echo -e "${YELLOW}警告: 找不到 dcp_worker${NC}"
    fi
    
    BIN_DIR="$bin_dir"
    echo -e "${GREEN}编译产物检查通过${NC}"
}

# 创建发布目录结构
create_release_structure() {
    local pkg_dir="$1"
    
    mkdir -p "$pkg_dir/bin"
    mkdir -p "$pkg_dir/lib"
    mkdir -p "$pkg_dir/config"
    mkdir -p "$pkg_dir/scripts/deploy"
    mkdir -p "$pkg_dir/scripts/release"
}

# 复制二进制文件
copy_binaries() {
    local pkg_dir="$1"
    
    echo -e "${BLUE}复制二进制文件...${NC}"
    
    cp "$BIN_DIR/dcp_manager" "$pkg_dir/bin/"
    
    if [ -f "$BIN_DIR/dcp_worker" ]; then
        cp "$BIN_DIR/dcp_worker" "$pkg_dir/bin/"
    fi
    
    # 复制依赖库
    local lib_dir="$PROJECT_ROOT/output/lib"
    if [ -d "$lib_dir" ]; then
        cp -r "$lib_dir"/*.so* "$pkg_dir/lib/" 2>/dev/null || true
    fi
    
    chmod +x "$pkg_dir/bin"/*
}

# 复制配置文件
copy_configs() {
    local pkg_dir="$1"
    
    echo -e "${BLUE}复制配置文件...${NC}"
    
    # 复制部署配置
    cp "$PROJECT_ROOT/dcp/scripts/deploy/cluster.conf" "$pkg_dir/config/cluster.conf.example"
    
    # 创建示例配置
    cat > "$pkg_dir/config/manager.conf.example" << 'EOF'
# DCP Manager 配置示例
[manager]
host = 0.0.0.0
http_port = 8710
rpc_port = 50051
data_dir = /var/lib/dcp/manager
store_type = sqlite
log_level = INFO
EOF

    cat > "$pkg_dir/config/worker.conf.example" << 'EOF'
# DCP Worker 配置示例
[worker]
worker_id = worker-1
http_port = 8711
rpc_port = 50052
manager_rpc_addr = 127.0.0.1:50051
slots = 4
heartbeat_interval = 5
labels = 
EOF
}

# 复制脚本
copy_scripts() {
    local pkg_dir="$1"
    
    echo -e "${BLUE}复制脚本文件...${NC}"
    
    # 部署脚本
    cp "$PROJECT_ROOT/dcp/scripts/deploy/start_cluster.sh" "$pkg_dir/scripts/deploy/"
    cp "$PROJECT_ROOT/dcp/scripts/deploy/stop_cluster.sh" "$pkg_dir/scripts/deploy/"
    cp "$PROJECT_ROOT/dcp/scripts/deploy/status.sh" "$pkg_dir/scripts/deploy/"
    cp "$PROJECT_ROOT/dcp/scripts/deploy/cluster.conf" "$pkg_dir/scripts/deploy/"
    
    # 发布脚本
    cp "$PROJECT_ROOT/dcp/scripts/release/deploy.sh" "$pkg_dir/scripts/release/"
    cp "$PROJECT_ROOT/dcp/scripts/release/rollback.sh" "$pkg_dir/scripts/release/"
    
    # 对账工具
    cp "$PROJECT_ROOT/dcp/scripts/check_consistency.sh" "$pkg_dir/scripts/"
    
    chmod +x "$pkg_dir/scripts"/*.sh
    chmod +x "$pkg_dir/scripts"/**/*.sh
}

# 生成版本文件
generate_version_file() {
    local pkg_dir="$1"
    
    echo -e "${BLUE}生成版本文件...${NC}"
    
    cat > "$pkg_dir/VERSION" << EOF
DCP Version: $VERSION
Release Date: $(date '+%Y-%m-%d %H:%M:%S')
Git Commit: $GIT_COMMIT
Platform: $(uname -s)-$(uname -m)
EOF
}

# 生成 README
generate_readme() {
    local pkg_dir="$1"
    
    cat > "$pkg_dir/README.md" << EOF
# DCP (Distributed Computing Platform) v$VERSION

## 目录结构

\`\`\`
├── bin/                    # 可执行文件
│   ├── dcp_manager         # Manager 进程
│   └── dcp_worker          # Worker 进程
├── lib/                    # 依赖库
├── config/                 # 配置文件
│   ├── cluster.conf.example
│   ├── manager.conf.example
│   └── worker.conf.example
├── scripts/                # 运维脚本
│   ├── deploy/             # 部署脚本
│   ├── release/            # 发布脚本
│   └── check_consistency.sh
└── VERSION                 # 版本信息
\`\`\`

## 快速启动

1. 修改配置文件
   \`\`\`bash
   cp config/cluster.conf.example config/cluster.conf
   # 编辑 config/cluster.conf
   \`\`\`

2. 启动集群
   \`\`\`bash
   ./scripts/deploy/start_cluster.sh
   \`\`\`

3. 查看状态
   \`\`\`bash
   ./scripts/deploy/status.sh
   \`\`\`

## API 端点

- Manager HTTP: http://localhost:8710
- Manager RPC: localhost:50051

## 更多文档

详见项目文档目录。
EOF
}

# 打包
create_package() {
    local pkg_name="$1"
    local pkg_dir="$RELEASE_DIR/$pkg_name"
    
    echo ""
    echo -e "${GREEN}=== 构建发布包: $pkg_name ===${NC}"
    echo ""
    
    # 清理旧包
    rm -rf "$pkg_dir"
    
    # 创建目录结构
    create_release_structure "$pkg_dir"
    
    # 复制文件
    copy_binaries "$pkg_dir"
    copy_configs "$pkg_dir"
    copy_scripts "$pkg_dir"
    generate_version_file "$pkg_dir"
    generate_readme "$pkg_dir"
    
    # 创建压缩包
    echo ""
    echo -e "${BLUE}创建压缩包...${NC}"
    
    cd "$RELEASE_DIR"
    tar -czf "${pkg_name}.tar.gz" "$pkg_name"
    
    local pkg_size=$(du -h "${pkg_name}.tar.gz" | cut -f1)
    
    echo ""
    echo -e "${GREEN}=== 构建完成 ===${NC}"
    echo "发布包: $RELEASE_DIR/${pkg_name}.tar.gz"
    echo "大小: $pkg_size"
    echo ""
}

# 使用帮助
usage() {
    echo "用法: $0 [选项]"
    echo ""
    echo "选项:"
    echo "  -v, --version VERSION  指定版本号 (默认: 从 VERSION 文件读取)"
    echo "  -o, --output DIR       输出目录 (默认: release/)"
    echo "  -h, --help             显示帮助信息"
    echo ""
    echo "示例:"
    echo "  $0                     # 构建发布包"
    echo "  $0 -v 1.0.1            # 指定版本号"
}

# 主函数
main() {
    local custom_version=""
    local output_dir=""
    
    while [[ $# -gt 0 ]]; do
        case $1 in
            -v|--version)
                custom_version="$2"
                shift 2
                ;;
            -o|--output)
                output_dir="$2"
                RELEASE_DIR="$output_dir"
                shift 2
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
    
    echo ""
    echo "=== DCP 发布包构建 ==="
    echo ""
    
    read_version
    
    if [ -n "$custom_version" ]; then
        VERSION="$custom_version"
    fi
    
    echo "版本: $VERSION"
    echo "Git Commit: $GIT_COMMIT"
    echo "平台: $(uname -s)-$(uname -m)"
    
    check_build_artifacts
    
    mkdir -p "$RELEASE_DIR"
    
    local pkg_name="dcp-${VERSION}-$(uname -s | tr '[:upper:]' '[:lower:]')-$(uname -m)"
    
    create_package "$pkg_name"
}

main "$@"

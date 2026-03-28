#!/usr/bin/env bash
#
# DCP 打包脚本
# 生成可独立部署的 package 目录，包含 Master、Worker、插件包及依赖
#
# 使用方法: ./bin/package.sh [debug|release]
#
# 输出目录结构:
#   package/
#   ├── master/
#   │   ├── bin/dcp_master
#   │   ├── lib/
#   │   ├── config/
#   │   └── run.sh
#   └── worker/
#       ├── bin/dcp_worker
#       ├── lib/
#       ├── plugins/
#       ├── config/
#       └── run.sh
#
set -euo pipefail

# 颜色输出
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BLUE='\033[0;34m'
NC='\033[0m'

# 脚本目录
ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_ROOT="${ROOT_DIR}/build"
PACKAGE_DIR="${ROOT_DIR}/package"

# 默认参数
MODE="${1:-release}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"

usage() {
    cat <<'USAGE'
Usage:
  bin/package.sh [debug|release]

生成可独立部署的 package 目录，包含所有依赖库、配置文件和插件包。

输出目录:
  package/
  ├── master/
  │   ├── bin/dcp_master          # Master 可执行文件
  │   ├── lib/                    # 依赖库
  │   ├── config/                 # 配置文件
  │   └── run.sh                  # 启动脚本
  └── worker/
      ├── bin/dcp_worker          # Worker 可执行文件
      ├── lib/                    # 依赖库
      ├── plugins/                # 插件包目录
      ├── config/                 # 配置文件
      └── run.sh                  # 启动脚本
USAGE
}

# 检查构建模式
case "${MODE}" in
    debug|release) ;;
    *)
        usage
        exit 1
        ;;
esac

BUILD_DIR="${BUILD_ROOT}/${MODE}"

# 检查二进制文件是否存在
check_binaries() {
    echo -e "${BLUE}检查构建产物...${NC}"
    
    local missing=()
    
    if [[ ! -x "${BUILD_DIR}/src/master/dcp_master" ]]; then
        missing+=("dcp_master")
    fi
    
    if [[ ! -x "${BUILD_DIR}/src/worker/dcp_worker" ]]; then
        missing+=("dcp_worker")
    fi
    
    if [[ ! -x "${BUILD_DIR}/plugins/bellhop/bin/dcp_plugin_bellhop" ]]; then
        missing+=("dcp_plugin_bellhop")
    fi

    if [[ ! -f "${BUILD_DIR}/plugins/bellhop/plugin.yaml" ]]; then
        missing+=("plugins/bellhop/plugin.yaml")
    fi
    
    if [[ ! -f "${BUILD_DIR}/src/algorithm/libbellhop_core.so" ]]; then
        missing+=("libbellhop_core.so")
    fi
    
    if [ ${#missing[@]} -gt 0 ]; then
        echo -e "${RED}错误: 缺少构建产物: ${missing[*]}${NC}"
        echo "请先运行: bin/build.sh ${MODE}"
        exit 1
    fi
    
    echo -e "${GREEN}构建产物检查通过${NC}"
}

# 创建目录结构
create_directories() {
    echo -e "${BLUE}创建目录结构...${NC}"
    
    # 清理旧目录
    rm -rf "${PACKAGE_DIR}"
    
    # Master 目录
    mkdir -p "${PACKAGE_DIR}/master/bin"
    mkdir -p "${PACKAGE_DIR}/master/lib"
    mkdir -p "${PACKAGE_DIR}/master/config"
    
    # Worker 目录
    mkdir -p "${PACKAGE_DIR}/worker/bin"
    mkdir -p "${PACKAGE_DIR}/worker/lib"
    mkdir -p "${PACKAGE_DIR}/worker/plugins"
    mkdir -p "${PACKAGE_DIR}/worker/config"
    
    echo -e "${GREEN}目录结构创建完成${NC}"
}

# 复制依赖库
copy_dependencies() {
    local binary="$1"
    local lib_dir="$2"
    
    # 获取所有依赖库
    local deps
    deps=$(ldd "${binary}" 2>/dev/null | grep "=>" | awk '{print $3}' | grep -v "^$" | sort -u)
    
    for dep in $deps; do
        # 跳过系统库（可选，根据需求调整）
        if [[ "$dep" == /lib/* ]] || [[ "$dep" == /lib64/* ]]; then
            # 复制系统库以确保独立性
            :
        fi
        
        if [[ -f "$dep" ]]; then
            cp -L "$dep" "${lib_dir}/" 2>/dev/null || true
        fi
    done
}

# 打包 Master
package_master() {
    echo -e "${BLUE}打包 Master...${NC}"
    
    local master_bin="${BUILD_DIR}/src/master/dcp_master"
    local dest_dir="${PACKAGE_DIR}/master"
    
    # 复制可执行文件
    cp "${master_bin}" "${dest_dir}/bin/"
    
    # 复制依赖库
    copy_dependencies "${master_bin}" "${dest_dir}/lib"
    
    # 复制 brpc 库（从 third_party）
    if [[ -f "${ROOT_DIR}/third_party/lib/x86_64/brpc/libbrpc.so" ]]; then
        cp -L "${ROOT_DIR}/third_party/lib/x86_64/brpc/libbrpc.so" "${dest_dir}/lib/"
    fi
    
    # 复制配置文件
    cp "${ROOT_DIR}/config/master.conf" "${dest_dir}/config/"
    cp "${ROOT_DIR}/config/workers.list" "${dest_dir}/config/"
    cp "${ROOT_DIR}/config/bellhop_default.json" "${dest_dir}/config/" 2>/dev/null || true
    
    # 创建启动脚本
    cat > "${dest_dir}/run.sh" <<'SCRIPT'
#!/bin/bash
# DCP Master 启动脚本
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# 设置库路径
export LD_LIBRARY_PATH="${SCRIPT_DIR}/lib:${LD_LIBRARY_PATH:-}"

# 默认参数
PORT="${DCP_MASTER_PORT:-8710}"
CONFIG="${DCP_MASTER_CONFIG:-${SCRIPT_DIR}/config/master.conf}"

# 启动 Master
exec "${SCRIPT_DIR}/bin/dcp_master" --port="${PORT}" --flagfile="${CONFIG}" "$@"
SCRIPT
    chmod +x "${dest_dir}/run.sh"
    
    echo -e "${GREEN}Master 打包完成${NC}"
}

# 打包 Worker
package_worker() {
    echo -e "${BLUE}打包 Worker...${NC}"
    
    local worker_bin="${BUILD_DIR}/src/worker/dcp_worker"
    local dest_dir="${PACKAGE_DIR}/worker"
    
    # 复制可执行文件
    cp "${worker_bin}" "${dest_dir}/bin/"
    
    # 复制依赖库
    copy_dependencies "${worker_bin}" "${dest_dir}/lib"
    
    # 复制 brpc 库（从 third_party）
    if [[ -f "${ROOT_DIR}/third_party/lib/x86_64/brpc/libbrpc.so" ]]; then
        cp -L "${ROOT_DIR}/third_party/lib/x86_64/brpc/libbrpc.so" "${dest_dir}/lib/"
    fi
    
    # 复制 bellhop_core 库
    if [[ -f "${BUILD_DIR}/src/algorithm/libbellhop_core.so" ]]; then
        cp "${BUILD_DIR}/src/algorithm/libbellhop_core.so" "${dest_dir}/lib/"
    fi
    
    # 复制插件
    mkdir -p "${dest_dir}/plugins/bellhop/bin"
    cp "${BUILD_DIR}/plugins/bellhop/plugin.yaml" "${dest_dir}/plugins/bellhop/"
    cp "${BUILD_DIR}/plugins/bellhop/bin/dcp_plugin_bellhop" "${dest_dir}/plugins/bellhop/bin/"
    
    # 复制插件依赖
    copy_dependencies "${BUILD_DIR}/plugins/bellhop/bin/dcp_plugin_bellhop" "${dest_dir}/lib"
    
    # 复制配置文件
    cp "${ROOT_DIR}/config/worker.conf" "${dest_dir}/config/"
    cp "${ROOT_DIR}/config/bellhop_default.json" "${dest_dir}/config/" 2>/dev/null || true
    
    # 创建启动脚本
    cat > "${dest_dir}/run.sh" <<'SCRIPT'
#!/bin/bash
# DCP Worker 启动脚本
set -e

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# 设置库路径（包含插件目录）
export LD_LIBRARY_PATH="${SCRIPT_DIR}/lib:${SCRIPT_DIR}/plugins/bellhop/bin:${LD_LIBRARY_PATH:-}"

# 默认参数
MASTER_ENDPOINT="${DCP_MASTER_ENDPOINT:-127.0.0.1:8710}"
WORKER_ENDPOINT="${DCP_WORKER_ENDPOINT:-127.0.0.1:8720}"
PLUGIN_DIR="${SCRIPT_DIR}/plugins/bellhop"
OUTPUT_DIR="${DCP_OUTPUT_DIR:-${SCRIPT_DIR}/outputs}"
CONFIG="${DCP_WORKER_CONFIG:-${SCRIPT_DIR}/config/worker.conf}"

# 创建输出目录
mkdir -p "${OUTPUT_DIR}"

# 启动 Worker
exec "${SCRIPT_DIR}/bin/dcp_worker" \
    --master_endpoint="${MASTER_ENDPOINT}" \
    --worker_endpoint="${WORKER_ENDPOINT}" \
    --plugin_dir="${PLUGIN_DIR}" \
    --output_dir="${OUTPUT_DIR}" \
    --flagfile="${CONFIG}" \
    "$@"
SCRIPT
    chmod +x "${dest_dir}/run.sh"
    
    echo -e "${GREEN}Worker 打包完成${NC}"
}

# 创建启动说明
create_readme() {
    cat > "${PACKAGE_DIR}/README.txt" <<'README'
DCP 部署包
===========

目录结构:
  master/          - Master 服务
  worker/          - Worker 服务

启动方式:

1. 启动 Master:
   cd master
   ./run.sh
   
   自定义端口:
   DCP_MASTER_PORT=9000 ./run.sh

2. 启动 Worker:
   cd worker
   ./run.sh
   
   自定义参数:
   DCP_MASTER_ENDPOINT=192.168.1.100:8710 \
   DCP_WORKER_ENDPOINT=192.168.1.101:8720 \
   ./run.sh

环境变量:

Master:
  DCP_MASTER_PORT      - 监听端口 (默认: 8710)
  DCP_MASTER_CONFIG    - 配置文件路径

Worker:
  DCP_MASTER_ENDPOINT  - Master 地址 (默认: 127.0.0.1:8710)
  DCP_WORKER_ENDPOINT  - Worker 监听地址 (默认: 127.0.0.1:8720)
  DCP_OUTPUT_DIR       - 输出目录 (默认: ./outputs)
  DCP_WORKER_CONFIG    - 配置文件路径

依赖说明:
  所有依赖库已打包至 lib/ 目录，无需额外安装。
README
    
    echo -e "${GREEN}README 创建完成${NC}"
}

# 显示打包结果
show_result() {
    echo ""
    echo -e "${GREEN}======================================${NC}"
    echo -e "${GREEN}  打包完成!${NC}"
    echo -e "${GREEN}======================================${NC}"
    echo ""
    echo "输出目录: ${PACKAGE_DIR}"
    echo ""
    echo "目录结构:"
    find "${PACKAGE_DIR}" -type f | head -30 | while read f; do
        echo "  ${f#${PACKAGE_DIR}/}"
    done
    echo ""
    echo "大小:"
    du -sh "${PACKAGE_DIR}/master" "${PACKAGE_DIR}/worker" 2>/dev/null || true
    echo ""
    echo "启动方式:"
    echo "  Master: cd ${PACKAGE_DIR}/master && ./run.sh"
    echo "  Worker: cd ${PACKAGE_DIR}/worker && ./run.sh"
}

# 主流程
main() {
    echo -e "${BLUE}======================================${NC}"
    echo -e "${BLUE}  DCP 打包脚本${NC}"
    echo -e "${BLUE}======================================${NC}"
    echo ""
    echo "构建模式: ${MODE}"
    echo "构建目录: ${BUILD_DIR}"
    echo "输出目录: ${PACKAGE_DIR}"
    echo ""
    
    check_binaries
    create_directories
    package_master
    package_worker
    create_readme
    show_result
}

main "$@"

#!/usr/bin/env bash
# =============================================================================
# DCP 启动脚本（dcpctl 内部调用，也可直接使用）
# =============================================================================
#
# 职责（且仅负责）：
#   - 读取 dcp.env（如存在）
#   - 选择固定配置和二进制
#   - 创建 run/log 目录
#   - 启动进程
#   - 写入纯数字 PID 文件
#   - --foreground 模式：exec 二进制（不写 PID，由 systemd 管理）
#
# 不包含：while-true 循环、自动重启、端口扫描、SQLite、包解析、注册检查。
#
# 用法:
#   start.sh standalone|master|worker [--foreground]
# =============================================================================

set -euo pipefail

# ------------------------------------------------------------------
# 自检测安装位置
# ------------------------------------------------------------------
PREFIX="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"

cd "${PREFIX}"
export LD_LIBRARY_PATH="${PREFIX}/lib:${LD_LIBRARY_PATH:-}"

# ------------------------------------------------------------------
# 加载环境文件（可选）
# ------------------------------------------------------------------
if [[ -f "${PREFIX}/conf/dcp.env" ]]; then
    # shellcheck disable=SC1091
    source "${PREFIX}/conf/dcp.env"
fi

# ------------------------------------------------------------------
# 参数解析
# ------------------------------------------------------------------
MODE=""
FOREGROUND=false

for arg in "$@"; do
    case "${arg}" in
        --foreground) FOREGROUND=true ;;
        -h|--help)
            echo "用法: start.sh standalone|master|worker [--foreground]"
            exit 0
            ;;
        *)
            if [[ -z "${MODE}" ]]; then
                MODE="${arg}"
            fi
            ;;
    esac
done

if [[ -z "${MODE}" ]]; then
    echo "用法: start.sh standalone|master|worker [--foreground]" >&2
    exit 1
fi

# ------------------------------------------------------------------
# 目录准备
# ------------------------------------------------------------------
RUN_DIR="${PREFIX}/run"
LOG_DIR="${PREFIX}/logs"
mkdir -p "${RUN_DIR}" "${LOG_DIR}"

# ------------------------------------------------------------------
# 配置路径
# ------------------------------------------------------------------
CONFIG="${PREFIX}/conf/dcp.yaml"
if [[ ! -f "${CONFIG}" ]]; then
    echo "错误: 未找到配置文件 ${CONFIG}" >&2
    exit 1
fi

# ------------------------------------------------------------------
# 启动服务进程
# ------------------------------------------------------------------
BINARY="${PREFIX}/bin/dcp_${MODE}"
PID_FILE="${RUN_DIR}/${MODE}.pid"

case "${MODE}" in
    standalone|master|worker) ;;
    *)
        echo "错误: 未知模式 '${MODE}'（支持: standalone, master, worker）" >&2
        exit 1
        ;;
esac

if [[ ! -x "${BINARY}" ]]; then
    echo "错误: 二进制不存在或不可执行: ${BINARY}" >&2
    exit 1
fi

# 检查是否已在运行
if [[ -f "${PID_FILE}" ]]; then
    existing_pid="$(head -1 "${PID_FILE}" 2>/dev/null | tr -d '[:space:]')"
    if [[ "${existing_pid}" =~ ^[0-9]+$ ]] && kill -0 "${existing_pid}" 2>/dev/null; then
        echo "[start.sh] ${MODE} 已在运行 (pid=${existing_pid})"
        exit 0
    fi
    # 无效 PID 文件，清理
    rm -f "${PID_FILE}"
fi

# foreground 模式：exec 二进制，生命周期由 systemd 管理
if ${FOREGROUND}; then
    exec "${BINARY}" --config="${CONFIG}"
fi

# 后台启动并写纯数字 PID 文件
"${BINARY}" --config="${CONFIG}" >> "${LOG_DIR}/${MODE}.log" 2>&1 &
pid=$!
echo "${pid}" > "${PID_FILE}"
echo "[start.sh] ${MODE} 已启动 (pid=${pid})"

#!/usr/bin/env bash
# =============================================================================
# DCP 停止脚本（dcpctl 内部调用，也可直接使用）
# =============================================================================
#
# 纯 PID 文件策略：
#   1. 读取纯数字 PID
#   2. 验证 /proc/<pid>/exe 匹配预期二进制（可选，不匹配仍继续）
#   3. SIGTERM
#   4. 等待（带超时）
#   5. 超时则 SIGKILL
#   6. 删除 PID 文件
#
# 不使用 pgrep/pkill。
#
# 用法:
#   stop.sh standalone|master|worker
#   stop.sh plugin <name> [expected_binary]
# =============================================================================

set -euo pipefail

# ------------------------------------------------------------------
# 自检测安装位置
# ------------------------------------------------------------------
PREFIX="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"

RUN_DIR="${PREFIX}/run"

# ------------------------------------------------------------------
# 参数解析
# ------------------------------------------------------------------
TARGET="${1:-}"
ARG2="${2:-}"
ARG3="${3:-}"

if [[ -z "${TARGET}" ]]; then
    echo "用法: stop.sh standalone|master|worker" >&2
    echo "      stop.sh plugin <name> [expected_binary]" >&2
    exit 1
fi

# ------------------------------------------------------------------
# 停止超时（秒）
# ------------------------------------------------------------------
STOP_TIMEOUT="${DCP_STOP_TIMEOUT:-15}"
STOP_POLL_INTERVAL_SECONDS=0.1
STOP_POLL_ATTEMPTS_PER_SECOND=10

# ------------------------------------------------------------------
# 核心停止逻辑
# ------------------------------------------------------------------
# 参数: pid_file  label  [expected_binary_name]
_stop_by_pidfile() {
    local pid_file="$1"
    local label="$2"
    local expected_binary="${3:-}"

    if [[ ! -f "${pid_file}" ]]; then
        echo "[stop.sh] ${label}: PID 文件不存在，无需停止"
        return 0
    fi

    local pid
    pid="$(head -1 "${pid_file}" 2>/dev/null | tr -d '[:space:]')"

    # 验证 PID 为纯数字
    if [[ ! "${pid}" =~ ^[0-9]+$ ]]; then
        echo "[stop.sh] ${label}: PID 文件内容无效 (${pid})，清理"
        rm -f "${pid_file}"
        return 0
    fi

    # 检查进程是否存活
    if ! kill -0 "${pid}" 2>/dev/null; then
        echo "[stop.sh] ${label}: 进程 (pid=${pid}) 已不存在，清理 PID 文件"
        rm -f "${pid_file}"
        return 0
    fi

    # 验证 /proc/<pid>/exe 是否匹配预期二进制（防止 PID 复用误杀）
    if [[ -n "${expected_binary}" ]] && [[ -L "/proc/${pid}/exe" ]]; then
        local actual_binary
        actual_binary="$(readlink "/proc/${pid}/exe" 2>/dev/null || true)"
        if [[ -n "${actual_binary}" ]] && [[ "$(basename "${actual_binary}")" != "${expected_binary}" ]]; then
            echo "[stop.sh] ${label}: PID 复用 detected — pid=${pid} 对应 $(basename "${actual_binary}")，非预期 ${expected_binary}，拒绝误杀"
            rm -f "${pid_file}"
            return 0
        fi
    fi

    # 发送 SIGTERM
    echo "[stop.sh] ${label}: 发送 SIGTERM (pid=${pid})"
    kill -TERM "${pid}" 2>/dev/null || true

    # 等待进程退出
    local wait_attempts=0
    local max_wait_attempts=$((STOP_TIMEOUT * STOP_POLL_ATTEMPTS_PER_SECOND))
    while kill -0 "${pid}" 2>/dev/null && [[ ${wait_attempts} -lt ${max_wait_attempts} ]]; do
        sleep "${STOP_POLL_INTERVAL_SECONDS}"
        wait_attempts=$((wait_attempts + 1))
    done

    # 超时则 SIGKILL
    if kill -0 "${pid}" 2>/dev/null; then
        echo "[stop.sh] ${label}: 超时 (${STOP_TIMEOUT}s)，发送 SIGKILL"
        kill -KILL "${pid}" 2>/dev/null || true
        sleep 0.5
    fi

    # 删除 PID 文件
    rm -f "${pid_file}"
    echo "[stop.sh] ${label}: 已停止"
    return 0
}

# ------------------------------------------------------------------
# 入口
# ------------------------------------------------------------------
case "${TARGET}" in
    standalone|master|worker)
        _stop_by_pidfile "${RUN_DIR}/${TARGET}.pid" "${TARGET}" "dcp_${TARGET}"
        ;;
    plugin)
        if [[ -z "${ARG2}" ]]; then
            echo "错误: stop.sh plugin 需要指定插件名" >&2
            exit 1
        fi
        _stop_by_pidfile "${RUN_DIR}/plugins/${ARG2}.pid" "plugin/${ARG2}" "${ARG3}"
        ;;
    *)
        echo "错误: 未知目标 '${TARGET}'（支持: standalone, master, worker, plugin）" >&2
        exit 1
        ;;
esac

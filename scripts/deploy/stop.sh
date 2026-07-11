#!/usr/bin/env bash
# =============================================================================
# DCP 停止脚本（dcpctl 内部调用，也可直接使用）
# =============================================================================
#
# 三层清理策略（由精确到模糊）：
#   1. PID 文件 → .run/dcp-supervisor.pid（daemon supervisor）
#                  .plugin_pids/supervisor.pid（插件 supervisor）
#      先 SIGTERM 等 15s 优雅退出，超时 SIGKILL，最后删 PID 文件
#   2. systemctl → 如果 systemd 管理 dcp.service，优先走 systemctl stop
#   3. pkill     → 兜底扫残留进程（处理非 daemon 模式 / PID 文件丢失）
#
# 用法:
#   stop.sh [all]          停止所有 DCP 进程（默认）
#   stop.sh standalone     仅停止 Standalone
#   stop.sh master         仅停止 Master
#   stop.sh worker         仅停止 Worker
#
set -euo pipefail

# --help
if [[ "${1:-}" == "-h" ]] || [[ "${1:-}" == "--help" ]]; then
    cat <<'EOF'
用法: dcpctl stop [服务名]

停止 DCP 进程。指定服务名则仅停止对应服务。

服务名:
  (无参数)    停止所有 DCP 进程
  standalone  仅停止 Standalone
  master      仅停止 Master
  worker      仅停止 Worker

示例:
  dcpctl stop                # 停止全部
  dcpctl standalone stop     # 仅停止 Standalone
EOF
    exit 0
fi

PREFIX="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
TARGET="${1:-all}"

# ------------------------------------------------------------------
# 辅助函数
# ------------------------------------------------------------------

# 通过 PID 文件停止进程（无 PID 文件时静默跳过，避免 set -e 触发退出）
# 参数: pid_file  label
_kill_by_pidfile() {
    local pid_file="$1" label="$2"
    if [[ ! -f "$pid_file" ]]; then
        return 0
    fi
    local pid
    pid=$(head -1 "$pid_file")
    if [[ -z "$pid" ]] || ! kill -0 "$pid" 2>/dev/null; then
        rm -f "$pid_file"
        return 0
    fi
    echo "  停止 ${label} (pid=${pid})..."
    kill -TERM "$pid" 2>/dev/null || true
    # 等待优雅退出
    local waited=0
    while kill -0 "$pid" 2>/dev/null && [[ $waited -lt 30 ]]; do
        sleep 0.5
        waited=$((waited + 1))
    done
    kill -KILL "$pid" 2>/dev/null || true
    rm -f "$pid_file"
    echo "  ${label} 已停止"
    return 0
}

# ------------------------------------------------------------------
# 清理 daemon supervisor（start.sh --daemon 写入）
# ------------------------------------------------------------------
_stop_supervisor() {
    _kill_by_pidfile "${PREFIX}/.run/dcp-supervisor.pid" "supervisor"
}

# ------------------------------------------------------------------
# 清理插件 supervisor（dcp-plugins start --daemon 写入）
# ------------------------------------------------------------------
_stop_watchdog() {
    _kill_by_pidfile "${PREFIX}/.plugin_pids/supervisor.pid" "plugin-supervisor"
}

# ------------------------------------------------------------------
# pkill 兜底
# ------------------------------------------------------------------
_pkill_dcp() {
    local pattern="$1"
    local label="$2"
    local pids
    pids=$(pgrep -f "$pattern" 2>/dev/null || true)
    if [[ -n "$pids" ]]; then
        echo "  停止残留 ${label} 进程: $pids"
        # shellcheck disable=SC2086
        kill -TERM $pids 2>/dev/null || true
        sleep 1
        # shellcheck disable=SC2086
        kill -KILL $pids 2>/dev/null || true
    fi
}

# ------------------------------------------------------------------
# 入口
# ------------------------------------------------------------------

echo "=== DCP 停止 ==="

case "${TARGET}" in
    all)
        # 如果 systemd 正在管理这些服务，优先使用 systemctl 优雅停止
        if command -v systemctl &>/dev/null; then
            systemctl stop dcp.service 2>/dev/null || true
        fi

        # 清理 daemon 模式的 supervisor / watchdog
        _stop_supervisor
        _stop_watchdog

        # 兜底：pkill 杀所有 DCP 进程（含直接启动的、未被 PID 文件覆盖的）
        _pkill_dcp "${PREFIX}/bin/dcp_" "dcp"
        _pkill_dcp "${PREFIX}/libexec/dcp_" "dcp-libexec"
        _pkill_dcp "${PREFIX}/plugins/model_manager/bin/dcp_model_manager" "dcp-model-manager"
        echo "DCP 已停止"
        ;;
    standalone)
        _stop_supervisor
        _pkill_dcp "${PREFIX}/bin/dcp_standalone" "standalone"
        ;;
    master)
        _stop_supervisor
        _pkill_dcp "${PREFIX}/bin/dcp_master" "master"
        ;;
    worker)
        _stop_supervisor
        _pkill_dcp "${PREFIX}/bin/dcp_worker" "worker"
        ;;
    *)
        echo "错误: 未知服务 '${TARGET}'（支持: all, standalone, master, worker）" >&2
        exit 1
        ;;
esac

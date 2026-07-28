#!/usr/bin/env bash
# =============================================================================
# DCP 启动脚本（dcpctl 内部调用，也可直接使用）
# =============================================================================
#
# 架构：
#   start.sh 是进程 supervisor，为每个模式提供内置重启循环。
#   通过 --daemon 标志支持后台守护化（nohup + PID 文件），
#   systemd 模式下（dcp.service）运行在前台，由 systemd 做外层兜底。
#
# Daemon 机制（--daemon）：
#   1. 检测 --daemon 标志 → re-exec 自身到 nohup 后台，标志替换为 --daemon-internal
#   2. 父进程写 PID 到 .run/dcp-supervisor.pid 后退出
#   3. 子进程检测 --daemon-internal → 写自身 PID → 进入重启循环
#   这样 stop.sh 可以通过 PID 文件精准清理 supervisor。
#
# 信号处理（仅 standalone 模式）：
#   SIGTERM/SIGINT → trap 先杀 dcp_standalone 子进程 → EXIT trap 清理插件
#   配合 systemd KillSignal=SIGTERM 实现优雅停止。
#
# 重启策略：
#   指数退避（1s, 2s, 4s, ... 上限 60s），默认最多 5 次
#   DCP_MAX_RESTART 环境变量覆盖上限（-1 = 无限）
#   退出码 0/130(SIGINT)/143(SIGTERM) 视为干净退出，不重启
#
# 用法:
#   start.sh [standalone|master|worker] [--daemon]
#   start.sh                           # 无参数 = 分布式 (Master + Worker)
# =============================================================================

set -euo pipefail

# ------------------------------------------------------------------
# 自检测安装位置
# ------------------------------------------------------------------
PREFIX="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"

cd "${PREFIX}"
export LD_LIBRARY_PATH="${PREFIX}/lib:${LD_LIBRARY_PATH:-}"

# ------------------------------------------------------------------
# 参数解析（--help 放最前，无需校验安装即可查看）
# ------------------------------------------------------------------
DAEMON=false
DAEMON_INTERNAL=false
MODE=""

for arg in "$@"; do
    case "$arg" in
        -d|--daemon)
            DAEMON=true
            ;;
        --daemon-internal)
            DAEMON_INTERNAL=true
            DAEMON=true
            ;;
        -h|--help)
            cat <<'EOF'
用法:
    dcpctl <s|m|w|standalone|master|worker> start [选项]
    dcpctl start [-s|-m|-w] [选项]               # 兼容旧语法

选项:
    -d, --daemon    守护模式：后台运行，崩溃自动重启
    -h, --help      显示帮助信息

说明:
    守护模式下进程异常退出或被 kill -9 后会自动重启。
    重启采用指数退避（1s, 2s, 4s, 8s, ... 上限 60s），默认最多重试 5 次。

环境变量:
    DCP_MAX_RESTART        最大重启次数（默认 5，-1 表示无限重试）

示例:
    dcpctl s start               前台运行 Standalone
    dcpctl s start -d            守护模式 Standalone
    dcpctl start -s -d           同上（兼容旧语法）
    dcpctl m start -d            守护模式启动 Master
    DCP_MAX_RESTART=-1 dcpctl s start -d   无限重试
EOF
            exit 0
            ;;
        -*)
            # 忽略其他 flag（如内部使用的 --config）
            ;;
        *)
            if [[ -z "$MODE" ]]; then
                MODE="$arg"
            fi
            ;;
    esac
done

# =========================================================================
# Daemon 入口：--daemon 时 re-exec 自身到 nohup 后台
# 父进程写 PID 后退出，子进程（--daemon-internal）继续执行重启循环。
# =========================================================================
PID_FILE="${PREFIX}/.run/dcp-supervisor.pid"
SUPERVISOR_LOG="${PREFIX}/logs/supervisor.log"

if $DAEMON && ! $DAEMON_INTERNAL; then
    mkdir -p "$(dirname "$PID_FILE")" "$(dirname "$SUPERVISOR_LOG")"

    # 检查是否已有 supervisor 在运行
    if [[ -f "$PID_FILE" ]]; then
        _old_pid=$(head -1 "$PID_FILE")
        if kill -0 "$_old_pid" 2>/dev/null; then
            echo "[start.sh] 守护进程已在运行 (pid=${_old_pid})"
            exit 0
        fi
        rm -f "$PID_FILE"
    fi

    # 构造参数：将 --daemon / -d 替换为 --daemon-internal
    _exec_args=()
    for _a in "$@"; do
        case "$_a" in
            --daemon|-d) _exec_args+=("--daemon-internal") ;;
            *)           _exec_args+=("$_a") ;;
        esac
    done

    nohup "$0" "${_exec_args[@]}" >> "${SUPERVISOR_LOG}" 2>&1 &
    echo $! > "$PID_FILE"
    echo "[start.sh] 守护进程已启动 (pid=$!)"
    echo "[start.sh] 日志: ${SUPERVISOR_LOG}"
    exit 0
fi

# daemon-internal 模式下写入自身的 PID（用于 stop.sh 精确清理）
if $DAEMON_INTERNAL; then
    mkdir -p "$(dirname "$PID_FILE")"
    echo $$ > "$PID_FILE"
fi

# 校验安装目录（延迟到 --help 之后）
if [[ ! -f "${PREFIX}/conf/dcp.yaml" ]]; then
    echo "错误: 未找到配置文件 ${PREFIX}/conf/dcp.yaml" >&2
    echo "请确认 DCP 已正确安装到此目录" >&2
    exit 1
fi
CONFIG="${PREFIX}/conf/dcp.yaml"

_read_yaml_value() {
    local section="$1"
    local key="$2"
    awk -v section="${section}" -v key="${key}" '
        $0 ~ "^" section ":" { in_section=1; next }
        in_section && $0 ~ "^[[:alnum:]_]+:" { in_section=0 }
        in_section && $0 ~ "^[[:space:]]*" key ":" {
            sub(/^[^:]*:[[:space:]]*/, "")
            gsub(/[\"]/, "")
            print
            exit
        }
    ' "${CONFIG}"
}

_start_models() {
    local register_to="$1"
    if [[ ! -x "${PREFIX}/bin/dcp-plugins" ]]; then
        return 0
    fi
    DCP_REGISTER_TO="${register_to}" "${PREFIX}/bin/dcp-plugins" start &
    model_supervisor_pid=$!
    echo "[start.sh] ModelHost supervisor 已启动，注册目标 ${register_to}"
}

_stop_models() {
    if [[ -n "${model_supervisor_pid:-}" ]]; then
        kill -TERM "${model_supervisor_pid}" 2>/dev/null || true
    fi
    if [[ -n "${PLUGIN_SUP_PID:-}" ]]; then
        kill -TERM "${PLUGIN_SUP_PID}" 2>/dev/null || true
    fi
    if [[ -x "${PREFIX}/bin/dcp-plugins" ]]; then
        "${PREFIX}/bin/dcp-plugins" stop 2>/dev/null || true
    fi
}

# ------------------------------------------------------------------
# 重启参数
# ------------------------------------------------------------------
MAX_RESTART="${DCP_MAX_RESTART:-5}"
MAX_DELAY=60

# 判断是否为"干净退出"（不需要重启）
_is_clean_exit() {
    local rc=$1
    [[ ${rc} -eq 0 ]] || [[ ${rc} -eq 130 ]] || [[ ${rc} -eq 143 ]]
}

# 计算重启延迟（指数退避，上限 MAX_DELAY 秒）
_restart_delay() {
    local count=$1
    local delay=$((1 << (count - 1)))
    [[ ${delay} -gt ${MAX_DELAY} ]] && echo ${MAX_DELAY} || echo ${delay}
}

# 检查是否超过重启上限（-1 表示无限）
_should_give_up() {
    local count=$1
    [[ ${MAX_RESTART} -ge 0 ]] && [[ ${count} -gt ${MAX_RESTART} ]]
}

# ------------------------------------------------------------------
# 分布式模式（Master + Worker）
# ------------------------------------------------------------------
run_distributed() {
    echo "[start.sh] 分布式模式启动中（崩溃自动重启）"

    local worker_endpoint
    worker_endpoint="$(_read_yaml_value worker endpoint)"
    if [[ -z "${worker_endpoint}" ]]; then
        echo "错误: 配置缺少 worker.endpoint，无法确定 ModelHost 注册目标" >&2
        exit 1
    fi

    # SIGTERM/SIGINT：转发信号到 master/worker 子进程，确保优雅退出
    trap 'echo "[start.sh] 收到停止信号，关闭分布式服务..."; \
          kill -TERM ${master_pid:-} ${worker_pid:-} 2>/dev/null; \
          _stop_models; wait; exit 0' INT TERM
    trap '_stop_models' EXIT

    local restart_count=0
    _start_models "${worker_endpoint}"

    while true; do
        # 启动两个进程
        "${PREFIX}/bin/dcp_master" --config="${CONFIG}" &
        local master_pid=$!
        echo "[start.sh] master started (pid=${master_pid})"

        "${PREFIX}/bin/dcp_worker" --config="${CONFIG}" &
        local worker_pid=$!
        echo "[start.sh] worker started (pid=${worker_pid})"

        # 监控循环：任一进程退出即触发重启
        local master_alive=true worker_alive=true
        while $master_alive && $worker_alive; do
            sleep 2
            kill -0 "$master_pid" 2>/dev/null || master_alive=false
            kill -0 "$worker_pid" 2>/dev/null || worker_alive=false
        done

        # 收集退出信息
        local master_rc="" worker_rc=""
        if ! $master_alive; then
            wait "$master_pid" 2>/dev/null && master_rc=$? || master_rc="signal"
            echo "[start.sh] master 退出 (rc=${master_rc})"
            kill "$worker_pid" 2>/dev/null || true
            wait "$worker_pid" 2>/dev/null || true
        fi
        if ! $worker_alive; then
            wait "$worker_pid" 2>/dev/null && worker_rc=$? || worker_rc="signal"
            echo "[start.sh] worker 退出 (rc=${worker_rc})"
            kill "$master_pid" 2>/dev/null || true
            wait "$master_pid" 2>/dev/null || true
        fi

        # 干净退出检测：两个都是正常退出信号
        if $master_alive && [[ "$worker_rc" =~ ^(0|130|143)$ ]]; then
            echo "[start.sh] worker 干净退出，停止 supervisor"
            exit 0
        fi

        restart_count=$((restart_count + 1))
        if _should_give_up "$restart_count"; then
            echo "[start.sh] 已崩溃 ${restart_count} 次，放弃重启"
            exit 1
        fi

        local delay
        delay=$(_restart_delay "$restart_count")
        echo "[start.sh] ${delay}s 后重启 (${restart_count}/${MAX_RESTART:-∞})"
        sleep ${delay}
    done
}

# ------------------------------------------------------------------
# Standalone 模式
# ------------------------------------------------------------------
run_standalone() {
    local standalone_port
    standalone_port="$(_read_yaml_value standalone port)"
    if [[ -z "${standalone_port}" ]]; then
        echo "错误: 配置缺少 standalone.port，无法确定 ModelHost 注册目标" >&2
        exit 1
    fi

    # 启动插件 watchdog（随 standalone 生命周期）
    if [[ -x "${PREFIX}/bin/dcp-plugins" ]]; then
        if [[ -n "${JOURNAL_STREAM:-}" ]]; then
            # systemd 环境：后台运行但不脱离进程组（不 daemon 化），
            # 确保 KillMode=mixed 可达，配合 EXIT trap 清理
            DCP_REGISTER_TO="127.0.0.1:${standalone_port}" "${PREFIX}/bin/dcp-plugins" start &
            PLUGIN_SUP_PID=$!
        else
            DCP_REGISTER_TO="127.0.0.1:${standalone_port}" "${PREFIX}/bin/dcp-plugins" start --daemon
        fi
        echo "[start.sh] 插件 supervisor 已启动"
    fi

    # 退出时清理插件
    _cleanup_plugins() {
        echo "[start.sh] 停止插件 supervisor..."
        # 先杀 supervisor，避免它把插件重新拉起
        local wpid
        wpid=$(head -1 "${PREFIX}/plugins/models/run/supervisor.pid" 2>/dev/null || true)
        if [[ -n "$wpid" ]]; then
            kill -TERM "$wpid" 2>/dev/null || true
            sleep 0.5
            kill -KILL "$wpid" 2>/dev/null || true
        fi
        echo "[start.sh] 停止插件进程..."
        "${PREFIX}/bin/dcp-plugins" stop 2>/dev/null || true
    }

    # SIGTERM/SIGINT：先杀 standalone 子进程，EXIT trap 负责清理插件
    _on_stop_signal() {
        echo "[start.sh] 收到停止信号，关闭 standalone..."
        [[ -n "${s_pid:-}" ]] && kill -TERM "$s_pid" 2>/dev/null || true
        wait "${s_pid:-}" 2>/dev/null || true
        exit 0
    }
    trap '_on_stop_signal' INT TERM
    trap '_cleanup_plugins' EXIT

    local restart_count=0
    echo "[start.sh] Standalone 启动中（崩溃自动重启，最多 ${MAX_RESTART:-∞} 次）"

    while true; do
        # 后台启动以捕获 PID，SIGTERM 时可精准 kill
        "${PREFIX}/bin/dcp_standalone" --config="${CONFIG}" &
        s_pid=$!
        local rc=0
        wait "$s_pid" || rc=$?

        if _is_clean_exit ${rc}; then
            echo "[start.sh] 退出 rc=${rc}，干净关闭"
            exit ${rc}
        fi

        restart_count=$((restart_count + 1))
        if _should_give_up "$restart_count"; then
            echo "[start.sh] 已崩溃 ${restart_count} 次，放弃重启"
            exit ${rc}
        fi

        local delay
        delay=$(_restart_delay "$restart_count")
        echo "[start.sh] 崩溃 (rc=${rc})，${delay}s 后重启 (${restart_count}/${MAX_RESTART:-∞})"
        sleep ${delay}
    done
}

# ------------------------------------------------------------------
# 单进程模式（Master / Worker）
# ------------------------------------------------------------------
run_single() {
    local role="$1"  # master 或 worker
    local binary="${PREFIX}/bin/dcp_${role}"

    local restart_count=0
    echo "[start.sh] ${role} 启动中（崩溃自动重启，最多 ${MAX_RESTART:-∞} 次）"

    while true; do
        local rc=0
        "${binary}" --config="${CONFIG}" || rc=$?

        if _is_clean_exit ${rc}; then
            echo "[start.sh] ${role} 退出 rc=${rc}，干净关闭"
            exit ${rc}
        fi

        restart_count=$((restart_count + 1))
        if _should_give_up "$restart_count"; then
            echo "[start.sh] ${role} 已崩溃 ${restart_count} 次，放弃重启"
            exit ${rc}
        fi

        local delay
        delay=$(_restart_delay "$restart_count")
        echo "[start.sh] ${role} 崩溃 (rc=${rc})，${delay}s 后重启 (${restart_count}/${MAX_RESTART:-∞})"
        sleep ${delay}
    done
}

# ------------------------------------------------------------------
# 入口
# ------------------------------------------------------------------
case "${MODE}" in
    ""|distributed)
        run_distributed
        ;;
    standalone|s)
        run_standalone
        ;;
    master|m)
        run_single "master"
        ;;
    worker|w)
        run_single "worker"
        ;;
    *)
        echo "用法: $0 [standalone|master|worker] [--daemon]" >&2
        echo "       $0                (分布式: Master + Worker)" >&2
        exit 1
        ;;
esac

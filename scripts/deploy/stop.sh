#!/usr/bin/env bash
# DCP 精确停止器：只按 PID 文件和 /proc/<pid>/exe 停止目标进程。

set -euo pipefail

PREFIX="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
RUN_DIR="${PREFIX}/run"
PLUGIN_RUN_DIR="${RUN_DIR}/plugins"
STOP_TIMEOUT="${DCP_STOP_TIMEOUT:-15}"
POLL_INTERVAL="0.05"
POLL_PER_SECOND=20
[[ "${STOP_TIMEOUT}" =~ ^[1-9][0-9]*$ ]] || {
    echo "错误: DCP_STOP_TIMEOUT 必须是正整数" >&2
    exit 1
}

die() {
    echo "错误: $*" >&2
    exit 1
}

validate_instance_name() {
    local name="$1"
    [[ "${name}" =~ ^[A-Za-z0-9][A-Za-z0-9._-]*$ ]] ||
        die "插件实例名只能包含字母、数字、点、下划线和连字符: ${name}"
    [[ "${name}" != "." && "${name}" != ".." ]] ||
        die "插件实例名无效: ${name}"
}

usage() {
    cat <<'EOF'
用法:
  stop.sh master|worker|standalone
  stop.sh plugin [model|host] <name>
EOF
    exit "${1:-0}"
}

read_pidfile() {
    local pid_file="$1" pid
    [[ -f "${pid_file}" ]] || return 0
    pid="$(head -n1 "${pid_file}" 2>/dev/null | tr -d '[:space:]')"
    [[ "${pid}" =~ ^[0-9]+$ ]] || return 0
    echo "${pid}"
}

is_alive() {
    local pid="${1:-}" state
    [[ -n "${pid}" ]] && [[ "${pid}" =~ ^[0-9]+$ ]] || return 1
    kill -0 "${pid}" 2>/dev/null || return 1
    if [[ -r "/proc/${pid}/stat" ]]; then
        state="$(awk '{print $3}' "/proc/${pid}/stat" 2>/dev/null || true)"
        [[ "${state}" != "Z" ]] || return 1
    fi
    return 0
}

exe_basename() {
    local pid="$1" target
    target="$(readlink "/proc/${pid}/exe" 2>/dev/null || true)"
    [[ -n "${target}" ]] && basename "${target}"
}

stop_by_pidfile() {
    local pid_file="$1" label="$2" expected_exe="$3"

    if [[ ! -f "${pid_file}" ]]; then
        echo "[stop.sh] ${label}: PID 文件不存在，无需停止"
        return 0
    fi

    local pid
    pid="$(read_pidfile "${pid_file}")"
    if [[ -z "${pid}" ]]; then
        echo "[stop.sh] ${label}: PID 文件内容无效，清理"
        rm -f "${pid_file}"
        return 0
    fi

    if ! is_alive "${pid}"; then
        echo "[stop.sh] ${label}: 进程已不存在，清理 PID 文件"
        rm -f "${pid_file}"
        return 0
    fi

    local actual
    actual="$(exe_basename "${pid}")"
    if [[ "${actual}" != "${expected_exe}" ]]; then
        echo "[stop.sh] ${label}: 检测到 PID 复用 — pid=${pid} 对应 ${actual:-unknown}，非预期 ${expected_exe}，拒绝误杀"
        rm -f "${pid_file}"
        return 0
    fi

    echo "[stop.sh] ${label}: 发送 SIGTERM (pid=${pid})"
    kill -TERM "${pid}" 2>/dev/null || true

    local attempts=0
    local max_attempts=$((STOP_TIMEOUT * POLL_PER_SECOND))
    while is_alive "${pid}" && [[ ${attempts} -lt ${max_attempts} ]]; do
        sleep "${POLL_INTERVAL}"
        attempts=$((attempts + 1))
    done

    if is_alive "${pid}"; then
        echo "[stop.sh] ${label}: 超时 (${STOP_TIMEOUT}s)，发送 SIGKILL"
        kill -KILL "${pid}" 2>/dev/null || true
        sleep 0.05
    fi
    if is_alive "${pid}"; then
        die "${label} 无法停止，保留 PID 文件: ${pid_file}"
    fi

    rm -f "${pid_file}"
    echo "[stop.sh] ${label}: 已停止"
}

resolve_plugin_type() {
    local requested_type="$1" name="$2"
    if [[ -n "${requested_type}" ]]; then
        PLUGIN_TYPE="${requested_type}"
        return
    fi

    local model_pid="${PLUGIN_RUN_DIR}/model-${name}.pid"
    local host_pid="${PLUGIN_RUN_DIR}/host-${name}.pid"
    local model_config="${PREFIX}/conf/plugins/models/${name}.yaml"
    local host_config="${PREFIX}/conf/plugins/hosts/${name}.yaml"

    if [[ -f "${model_pid}" && -f "${host_pid}" ]]; then
        die "插件 ${name} 同时存在 model/host PID，请显式指定类型"
    elif [[ -f "${model_pid}" ]]; then
        PLUGIN_TYPE="model"
    elif [[ -f "${host_pid}" ]]; then
        PLUGIN_TYPE="host"
    elif [[ -f "${model_config}" && -f "${host_config}" ]]; then
        die "插件 ${name} 同时存在 model/host 配置，请显式指定类型"
    elif [[ -f "${model_config}" ]]; then
        PLUGIN_TYPE="model"
    elif [[ -f "${host_config}" ]]; then
        PLUGIN_TYPE="host"
    else
        # 无配置、无 PID 时保持 stop 幂等；默认 model 只用于定位一个不存在的 PID 文件。
        PLUGIN_TYPE="model"
    fi
}

main() {
    [[ $# -gt 0 ]] || usage 1
    local target="$1"
    shift

    case "${target}" in
        master|worker|standalone)
            [[ $# -eq 0 ]] || die "未知参数: $*"
            stop_by_pidfile \
                "${RUN_DIR}/${target}.pid" \
                "${target}" \
                "dcp_${target}"
            ;;
        plugin)
            local type=""
            if [[ "${1:-}" == "model" || "${1:-}" == "host" ]]; then
                type="$1"
                shift
            fi
            local name="${1:-}"
            [[ -n "${name}" ]] || die "stop.sh plugin 需要实例名"
            validate_instance_name "${name}"
            shift
            [[ $# -eq 0 ]] || die "未知参数: $*"
            resolve_plugin_type "${type}" "${name}"
            local expected="dcp_model_host"
            [[ "${PLUGIN_TYPE}" == "host" ]] && expected="dcp_plugin_host"
            stop_by_pidfile \
                "${PLUGIN_RUN_DIR}/${PLUGIN_TYPE}-${name}.pid" \
                "plugin/${PLUGIN_TYPE}/${name}" \
                "${expected}"
            ;;
        *)
            die "未知停止目标: ${target}"
            ;;
    esac
}

main "$@"

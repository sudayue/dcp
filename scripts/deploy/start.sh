#!/usr/bin/env bash
# DCP 精确启动器：只定位二进制/配置、启动进程并维护 PID 文件。
# Plugin 包、endpoint、Worker 地址和 plugin_id 全部由 C++ Host 解析。

set -euo pipefail

PREFIX="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
CONFIG_FILE="${PREFIX}/conf/dcp.yaml"
RUN_DIR="${PREFIX}/run"
LOG_DIR="${PREFIX}/logs"
PLUGIN_RUN_DIR="${RUN_DIR}/plugins"
PLUGIN_LOG_DIR="${LOG_DIR}/plugins"

cd "${PREFIX}"
export LD_LIBRARY_PATH="${PREFIX}/lib:${LD_LIBRARY_PATH:-}"

if [[ -f "${PREFIX}/conf/dcp.env" ]]; then
    # shellcheck disable=SC1091
    source "${PREFIX}/conf/dcp.env"
fi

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
    cat <<'USAGE'
用法:
  start.sh master|worker|standalone [--foreground]
  start.sh plugin [model|host] <name> [--foreground]
USAGE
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

locate_plugin_config() {
    local requested_type="$1" name="$2"
    local model_config="${PREFIX}/conf/plugins/models/${name}.yaml"
    local host_config="${PREFIX}/conf/plugins/hosts/${name}.yaml"

    case "${requested_type}" in
        model)
            [[ -f "${model_config}" ]] || die "Model 实例配置不存在: ${model_config}"
            PLUGIN_TYPE="model"
            PLUGIN_CONFIG="${model_config}"
            ;;
        host)
            [[ -f "${host_config}" ]] || die "Host 实例配置不存在: ${host_config}"
            PLUGIN_TYPE="host"
            PLUGIN_CONFIG="${host_config}"
            ;;
        "")
            if [[ -f "${model_config}" && -f "${host_config}" ]]; then
                die "插件实例名 ${name} 同时存在 model/host 配置，请显式指定类型"
            elif [[ -f "${model_config}" ]]; then
                PLUGIN_TYPE="model"
                PLUGIN_CONFIG="${model_config}"
            elif [[ -f "${host_config}" ]]; then
                PLUGIN_TYPE="host"
                PLUGIN_CONFIG="${host_config}"
            else
                die "插件实例配置不存在: ${name}"
            fi
            ;;
        *)
            die "插件类型必须是 model 或 host"
            ;;
    esac
}

prepare_plugin_command() {
    local name="$1"
    if [[ "${PLUGIN_TYPE}" == "model" ]]; then
        local binary="${PREFIX}/plugins/models/bin/dcp_model_host"
        [[ -x "${binary}" ]] || die "ModelHost 不可执行: ${binary}"
        EXPECTED_EXE="dcp_model_host"
        PROCESS_COMMAND=("${binary}" "--config=${PLUGIN_CONFIG}")
    else
        local binary="${PREFIX}/plugins/hosts/bin/dcp_plugin_host"
        [[ -x "${binary}" ]] || binary="${PREFIX}/bin/dcp_plugin_host"
        [[ -x "${binary}" ]] || die "PluginHost 不可执行"
        EXPECTED_EXE="dcp_plugin_host"
        PROCESS_COMMAND=("${binary}" "--config=${PLUGIN_CONFIG}")
    fi

    PID_FILE="${PLUGIN_RUN_DIR}/${PLUGIN_TYPE}-${name}.pid"
    LOG_FILE="${PLUGIN_LOG_DIR}/${PLUGIN_TYPE}-${name}.log"
    LABEL="plugin/${PLUGIN_TYPE}/${name}"
}

prepare_core_command() {
    local service="$1"
    case "${service}" in
        master|worker|standalone) ;;
        *) die "未知核心服务: ${service}" ;;
    esac

    [[ -f "${CONFIG_FILE}" ]] || die "主配置不存在: ${CONFIG_FILE}"
    local binary="${PREFIX}/bin/dcp_${service}"
    [[ -x "${binary}" ]] || die "二进制不可执行: ${binary}"

    EXPECTED_EXE="dcp_${service}"
    PROCESS_COMMAND=("${binary}" "--config=${CONFIG_FILE}")
    PID_FILE="${RUN_DIR}/${service}.pid"
    LOG_FILE="${LOG_DIR}/${service}.log"
    LABEL="${service}"
}

start_process() {
    local foreground="$1"
    mkdir -p "$(dirname "${PID_FILE}")" "$(dirname "${LOG_FILE}")"

    local existing
    existing="$(read_pidfile "${PID_FILE}")"
    if is_alive "${existing}"; then
        local actual
        actual="$(exe_basename "${existing}")"
        if [[ "${actual}" == "${EXPECTED_EXE}" ]]; then
            echo "[start.sh] ${LABEL} 已在运行 (pid=${existing})"
            return 0
        fi
        die "${LABEL} PID 文件指向其他进程: pid=${existing}, exe=${actual:-unknown}"
    fi
    rm -f "${PID_FILE}"

    if [[ "${foreground}" == "true" ]]; then
        exec "${PROCESS_COMMAND[@]}"
    fi

    "${PROCESS_COMMAND[@]}" >>"${LOG_FILE}" 2>&1 &
    local pid=$!
    printf '%s\n' "${pid}" >"${PID_FILE}"

    # 只识别立即启动失败；业务 ready 与注册状态由 dcpctl status 查询 RuntimeDb。
    sleep 0.05
    if ! is_alive "${pid}"; then
        rm -f "${PID_FILE}"
        die "${LABEL} 启动后立即退出，请查看 ${LOG_FILE}"
    fi
    local actual
    actual="$(exe_basename "${pid}")"
    if [[ "${actual}" != "${EXPECTED_EXE}" ]]; then
        kill -TERM "${pid}" 2>/dev/null || true
        rm -f "${PID_FILE}"
        die "${LABEL} 启动进程不匹配: ${actual:-unknown}"
    fi

    echo "[start.sh] ${LABEL} 已启动 (pid=${pid})"
    echo "  日志: ${LOG_FILE}"
}

main() {
    [[ $# -gt 0 ]] || usage 1
    local target="$1"
    shift
    local foreground=false

    if [[ "${target}" == "plugin" ]]; then
        local type=""
        if [[ "${1:-}" == "model" || "${1:-}" == "host" ]]; then
            type="$1"
            shift
        fi
        local name="${1:-}"
        [[ -n "${name}" ]] || die "start.sh plugin 需要实例名"
        validate_instance_name "${name}"
        shift
        [[ "${1:-}" == "--foreground" ]] && foreground=true && shift
        [[ $# -eq 0 ]] || die "未知参数: $*"
        locate_plugin_config "${type}" "${name}"
        prepare_plugin_command "${name}"
    else
        [[ "${1:-}" == "--foreground" ]] && foreground=true && shift
        [[ $# -eq 0 ]] || die "未知参数: $*"
        prepare_core_command "${target}"
    fi

    start_process "${foreground}"
}

main "$@"

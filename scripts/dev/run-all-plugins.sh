#!/usr/bin/env bash
# =============================================================================
# DCP 批量插件启动/停止脚本
# =============================================================================
# 扫描 ./plugins/ 目录下所有可用插件，为每个插件启动独立进程：
# - 源码构建插件（plugin.yaml）：dcp_plugin_host
# - ZIP 算法包（model_info.json）：dcp_model_manager
# 端口从 BASE_PORT（默认 8721）开始递增分配。
#
# 用法：
#   ./scripts/dev/run-all-plugins.sh [start|stop|status] [build_mode]
#
# 示例：
#   ./scripts/dev/run-all-plugins.sh start              # 启动所有插件（debug 模式）
#   ./scripts/dev/run-all-plugins.sh start release      # release 模式
#   ./scripts/dev/run-all-plugins.sh stop               # 停止所有插件
#   ./scripts/dev/run-all-plugins.sh status             # 查看所有插件状态
#
# ZIP 插件 catalog id 匹配（可选，仅 ZIP 算法包生效）：
#   dcp_model_manager 启动时用 catalog JSON 与 model_info.json 做字段匹配，
#   得到 catalog id（无匹配则为 -1）。catalog id 用于作业的 id 路由和模型展示。
#
#   启用方法：
#     1. 将 catalog JSON 放入 config/ 目录（如 config/PROPOGATION.json）
#     2. 编辑 config/dcp.yaml，添加：
#          plugin.catalog_path: "PROPOGATION.json"
#        （脚本自动 awk 读取、解析为绝对路径、注入 --catalog 参数）
#     3. 正常使用 ./scripts/dev/run-all-plugins.sh start
#
#   禁用（默认）：不设置 catalog_path 或文件不存在 → 不传 --catalog → catalogId=-1

# =============================================================================

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/../.." && pwd)"

ACTION="${1:-start}"
MODE="${2:-debug}"

BUILD_DIR="${ROOT_DIR}/build/${MODE}"
PLUGIN_HOST_BIN="${BUILD_DIR}/plugin_host/dcp_plugin_host"
MODEL_MANAGER_BIN="${BUILD_DIR}/bin/dcp_model_manager"
PLUGINS_DIR="${ROOT_DIR}/runtime/plugins"
PID_DIR="${ROOT_DIR}/runtime/.plugin_pids"
LOG_DIR="${ROOT_DIR}/runtime/logs/plugins"

BASE_PORT=8721

# Worker 端点（插件自注册目标）。standalone 模式下 = 127.0.0.1:<standalone.port>。
WORKER_PORT=$(awk '/^standalone:/{f=1} f&&/^[[:space:]]*port:/{print $2; exit}' "${ROOT_DIR}/config/dcp.yaml")
WORKER_PORT="${WORKER_PORT:-8710}"
WORKER_ENDPOINT="127.0.0.1:${WORKER_PORT}"

# 可选 catalog（dcp.yaml plugin.catalog_path 指向的文件）
CATALOG_FLAG=""
CATALOG_NAME=$(awk '/^plugin:/{f=1} f&&/catalog_path:/{gsub(/[" ]/,"",$2); print $2; exit}' "${ROOT_DIR}/config/dcp.yaml")
if [[ -n "${CATALOG_NAME}" && -f "${ROOT_DIR}/config/${CATALOG_NAME}" ]]; then
    CATALOG_FLAG="--catalog ${ROOT_DIR}/config/${CATALOG_NAME}"
fi

# ------------------------------------------------------------------
# 工具函数
# ------------------------------------------------------------------
find_plugins() {
    # 扫描 plugins/ 下所有有效插件目录，输出 "name|base_dir|lib_path|type"
    # type: zip（仅有 model_info.json），yaml（有 plugin.yaml）
    if [[ ! -d "${PLUGINS_DIR}" ]]; then
        return
    fi

    for d in "${PLUGINS_DIR}"/*/; do
        [[ -d "$d" ]] || continue
        local name=$(basename "$d")
        [[ "$name" == "README.md" ]] && continue

        local lib_path=""
        local ptype=""

        if [[ -f "$d/model_info.json" ]]; then
            # ZIP 算法包：dcp_model_manager 直接 dlopen 算法 .so（--model_dir，无需 lib_path）
            ptype="zip"
            lib_path=""
        elif [[ -f "$d/plugin.yaml" ]]; then
            ptype="yaml"
            # 源构建插件：library 字段指向自己的 .so（导出 DCPCreatePlugin）
            lib_path=$(grep '^library:' "$d/plugin.yaml" | sed 's/^library:[[:space:]]*//' | tr -d '"')
            if [[ -z "$lib_path" ]]; then
                echo "  [skip] $name: plugin.yaml has no library field" >&2
                continue
            fi
            # 解析相对路径
            if [[ "$lib_path" == ./* || "$lib_path" == ../* ]]; then
                lib_path="$d/$lib_path"
            elif [[ "$lib_path" != /* ]]; then
                lib_path="$d/$lib_path"
            fi
        else
            echo "  [skip] $name: no plugin.yaml or model_info.json" >&2
            continue
        fi

        # zip 类型无 lib_path，跳过存在性校验；yaml 类型校验 .so 存在
        if [[ "$ptype" == "yaml" && ! -f "$lib_path" ]]; then
            echo "  [warn] $name: library not found at $lib_path, skipping" >&2
            continue
        fi

        echo "${name}|${d}|${lib_path}|${ptype}"
    done
}

# ------------------------------------------------------------------
# 启动单个插件进程（后台），返回 0=已启动 1=跳过
# 参数: <name> <base_dir> <lib_path> <ptype> <port> <log_file>
# ------------------------------------------------------------------
launch_plugin() {
    local name="$1" base_dir="$2" lib_path="$3" ptype="$4" port="$5" log_file="$6"

    if [[ "${ptype}" == "zip" ]]; then
        if [[ ! -f "${MODEL_MANAGER_BIN}" ]]; then
            echo "  [skip] $name: dcp_model_manager not found at ${MODEL_MANAGER_BIN}" >&2
            return 1
        fi
        # shellcheck disable=SC2086  # CATALOG_FLAG 需按词分割
        nohup env LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}:${base_dir}/lib" \
            "${MODEL_MANAGER_BIN}" \
            --model_dir "${base_dir}" \
            --rpc "0.0.0.0:${port}" \
            --register_to "${WORKER_ENDPOINT}" \
            ${CATALOG_FLAG} \
            > "${log_file}" 2>&1 &
    else
        if [[ ! -f "${PLUGIN_HOST_BIN}" ]]; then
            echo "  [skip] $name: dcp_plugin_host not found at ${PLUGIN_HOST_BIN}" >&2
            return 1
        fi
        nohup env LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}:${base_dir}/lib" \
            "${PLUGIN_HOST_BIN}" \
            "0.0.0.0:${port}" \
            -1 \
            "${base_dir}" \
            "${lib_path}" \
            > "${log_file}" 2>&1 &
    fi
    return 0
}

# ------------------------------------------------------------------
# 启动所有插件
# ------------------------------------------------------------------
do_start() {
    # 环境准备
    "${SCRIPT_DIR}/setup-host-env.sh" "${MODE}" > /dev/null

    # 预解压 ZIP 插件（确保 plugins/ 目录下有已解压的插件）
    "${SCRIPT_DIR}/extract-plugins.sh"

    # LD_LIBRARY_PATH
    # Conan 模式：source conanrun.sh 指向 Conan cache
    if [[ ! -f "${BUILD_DIR}/conanrun.sh" ]]; then
        echo "错误: 未找到 ${BUILD_DIR}/conanrun.sh，请先运行 scripts/build.sh ${MODE}" >&2
        exit 1
    fi
    export LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"
    # shellcheck disable=SC1091
    source "${BUILD_DIR}/conanrun.sh"
    export LD_LIBRARY_PATH="${BUILD_DIR}/lib:${LD_LIBRARY_PATH:-}"

    cd "${ROOT_DIR}/runtime"
    mkdir -p "${PID_DIR}" "${LOG_DIR}"

    echo "=== DCP Batch Plugin Launcher (mode=${MODE}) ==="
    echo ""

    local port=${BASE_PORT}
    local started=0
    local skipped=0

    while IFS='|' read -r name base_dir lib_path ptype; do
        [[ -z "$name" ]] && continue

        # 检查是否已在运行
        local pid_file="${PID_DIR}/${name}.pid"
        if [[ -f "$pid_file" ]]; then
            local old_pid=$(head -1 "$pid_file")
            if kill -0 "$old_pid" 2>/dev/null; then
                echo "  [skip] $name (pid=$old_pid already running on port $(grep -oP 'port=\K\d+' "$pid_file" 2>/dev/null || echo '?'))"
                skipped=$((skipped + 1))
                port=$((port + 1))
                continue
            else
                rm -f "$pid_file"
            fi
        fi

        # 确保端口不冲突
        while ss -tlnp 2>/dev/null | grep -q ":${port} " || netstat -tlnp 2>/dev/null | grep -q ":${port} "; do
            port=$((port + 1))
        done

        local log_file="${LOG_DIR}/${name}.log"

        echo "  [$((started + 1))] Starting ${name} on port ${port} (type=${ptype})..."

        if launch_plugin "${name}" "${base_dir}" "${lib_path}" "${ptype}" "${port}" "${log_file}"; then
            local pid=$!
            echo "${pid}" > "${pid_file}"
            echo "port=${port}" >> "${pid_file}"
            echo "       pid=${pid} log=${log_file}"
            started=$((started + 1))
        else
            skipped=$((skipped + 1))
        fi
        port=$((port + 1))

        # 短暂间隔，避免并发启动冲击
        sleep 0.3
    done < <(find_plugins)

    echo ""
    echo "=== Summary: started=${started} skipped=${skipped} ==="
    echo "  PID files: ${PID_DIR}/"
    echo "  Logs:      ${LOG_DIR}/"
    echo "  Stop all:  $0 stop"
    echo ""
}

# ------------------------------------------------------------------
# 停止所有插件
# ------------------------------------------------------------------
do_stop() {
    echo "=== Stopping all plugins ==="

    if [[ ! -d "${PID_DIR}" ]]; then
        echo "  No PID directory found (${PID_DIR}), nothing to stop"
        return
    fi

    local stopped=0
    for pid_file in "${PID_DIR}"/*.pid; do
        [[ -f "$pid_file" ]] || continue
        local name=$(basename "$pid_file" .pid)
        local pid=$(head -1 "$pid_file")

        if kill -0 "$pid" 2>/dev/null; then
            echo "  Stopping ${name} (pid=${pid})..."
            kill -TERM "$pid" 2>/dev/null || true
            # 等待进程退出
            for i in $(seq 1 20); do
                kill -0 "$pid" 2>/dev/null || break
                sleep 0.1
            done
            # 强制杀死
            kill -KILL "$pid" 2>/dev/null || true
            stopped=$((stopped + 1))
        else
            echo "  [skip] ${name} (pid=${pid} not running)"
        fi
        rm -f "$pid_file"
    done

    echo "  Stopped: ${stopped} plugin(s)"
}

# ------------------------------------------------------------------
# 查看状态
# ------------------------------------------------------------------
do_status() {
    echo "=== Plugin Status ==="

    if [[ ! -d "${PID_DIR}" ]]; then
        echo "  No plugins managed by this script (PID dir not found)"
        return
    fi

    local running=0
    local dead=0
    for pid_file in "${PID_DIR}"/*.pid; do
        [[ -f "$pid_file" ]] || continue
        local name=$(basename "$pid_file" .pid)
        local pid=$(head -1 "$pid_file")
        local port=$(grep -oP 'port=\K\d+' "$pid_file" 2>/dev/null || echo "?")

        if kill -0 "$pid" 2>/dev/null; then
            echo "  ✅ ${name}  pid=${pid}  port=${port}"
            running=$((running + 1))
        else
            echo "  ❌ ${name}  pid=${pid} (dead)  port=${port}"
            dead=$((dead + 1))
        fi
    done

    echo ""
    echo "  Running: ${running}  Dead: ${dead}"

    # 也列出不在管理中的插件进程（dcp_plugin_host / dcp_model_manager）
    local orphans
    orphans=$(pgrep -f "dcp_plugin_host|dcp_model_manager" 2>/dev/null || true)
    if [[ -n "$orphans" ]]; then
        echo ""
        echo "  All plugin processes (dcp_plugin_host / dcp_model_manager):"
        ps -p $orphans -o pid,args --no-headers 2>/dev/null | while read -r line; do
            echo "    $line"
        done
    fi
}

# ------------------------------------------------------------------
# 主入口
# ------------------------------------------------------------------
case "${ACTION}" in
    start)
        do_start
        ;;
    stop)
        do_stop
        ;;
    status)
        do_status
        ;;
    restart)
        do_stop
        sleep 1
        do_start
        ;;
    watch)
        echo "=== DCP Plugin Watchdog ==="
        echo "Press Ctrl+C to stop"

        # 加载插件列表
        declare -A _PLUGIN_BASE _PLUGIN_LIB _PLUGIN_PORT _PLUGIN_TYPE
        while IFS='|' read -r _name _base_dir _lib_path _ptype; do
            [[ -z "$_name" ]] && continue
            _PLUGIN_BASE["$_name"]="$_base_dir"
            _PLUGIN_LIB["$_name"]="$_lib_path"
            _PLUGIN_TYPE["$_name"]="$_ptype"
        done < <(find_plugins 2>/dev/null)

        if [[ ${#_PLUGIN_BASE[@]} -eq 0 ]]; then
            echo "No plugins found, exiting"; exit 0
        fi

        # 启动所有
        do_start

        # 监控循环
        trap 'echo "Watchdog stopped"; exit 0' INT TERM
        while true; do
            sleep 5
            for _name in "${!_PLUGIN_BASE[@]}"; do
                _w_pid_file="${PID_DIR}/${_name}.pid"
                if [[ ! -f "$_w_pid_file" ]]; then continue; fi
                _w_pid=$(head -1 "$_w_pid_file")
                if ! kill -0 "$_w_pid" 2>/dev/null; then
                    _w_old_port=$(grep -oP 'port=\K\d+' "$_w_pid_file" 2>/dev/null || echo "8721")
                    _w_base_dir="${_PLUGIN_BASE[$_name]}"
                    _w_lib_path="${_PLUGIN_LIB[$_name]}"
                    _w_ptype="${_PLUGIN_TYPE[$_name]}"
                    echo "  [watchdog] ${_name} (pid=${_w_pid}) died, restarting on port ${_w_old_port}"
                    launch_plugin "${_name}" "${_w_base_dir}" "${_w_lib_path}" "${_w_ptype}" \
                        "${_w_old_port}" "${LOG_DIR}/${_name}.log"
                    echo "${!}" > "$_w_pid_file"; echo "port=${_w_old_port}" >> "$_w_pid_file"
                fi
            done
        done
        ;;
    *)
        echo "用法: $0 {start|stop|status|restart|watch} [build_mode]"
        exit 1
        ;;
esac

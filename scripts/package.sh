#!/usr/bin/env bash
#
# DCP 发布包构建脚本
# 支持分布式（distributed）和单机（standalone）两种打包模式，
# 自动发现插件，不再硬编码特定插件路径。
#
# 用法:
#   ./scripts/package.sh distributed [debug|release]
#   ./scripts/package.sh standalone  [debug|release]
#
# 输出:
#   dist/dcp-<version>-<mode>-<arch>.tar.gz            (分布式)
#   dist/dcp-standalone-<version>-<mode>-<arch>.tar.gz  (单机)
#
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ARCH="$(uname -m)"
DIST_ROOT="${ROOT_DIR}/dist"

# ---------------------------------------------------------------------------
# 辅助函数
# ---------------------------------------------------------------------------

usage() {
    cat <<'EOF'
用法:
  ./scripts/package.sh distributed [debug|release]
  ./scripts/package.sh standalone  [debug|release]

模式:
  distributed  分布式部署（Master + Worker + PluginHost）
  standalone   单机部署（Standalone 进程 + 本地插件加载）

示例:
  ./scripts/package.sh distributed release
  ./scripts/package.sh standalone  debug
EOF
    exit 1
}

# 检查必需文件是否存在
require_file() {
    local path="$1"
    local desc="${2:-$1}"
    if [[ ! -e "${path}" ]]; then
        echo "错误: 缺少 ${desc}" >&2
        echo "  路径: ${path}" >&2
        echo "  请先运行 ./bin/build.sh ${MODE}" >&2
        exit 1
    fi
}

# 解析 ldd 输出，返回非系统依赖的 .so 路径列表
resolve_ldd_deps() {
    local binary="$1"
    ldd "${binary}" 2>/dev/null \
        | awk '/=>/ {print $3}' \
        | grep -v '^$' \
        | sort -u \
        | while read -r dep; do
            case "${dep}" in
                /usr/lib/*|/lib/*|/lib64/*|*ld-linux*|linux-vdso*)
                    continue ;;
            esac
            if [[ -f "${dep}" ]]; then
                echo "${dep}"
            fi
        done
}

# 收集所有二进制和插件的共享库依赖（去重）
collect_and_copy_deps() {
    local dest_dir="$1"
    shift
    local -a binaries=("$@")

    local tmpfile
    tmpfile="$(mktemp)"

    for bin in "${binaries[@]}"; do
        if [[ -f "${bin}" ]]; then
            resolve_ldd_deps "${bin}" >> "${tmpfile}"
        fi
    done

    # 也收集插件 .so 文件的依赖
    while IFS= read -r sofile; do
        resolve_ldd_deps "${sofile}" >> "${tmpfile}"
    done < <(find "${BUILD_DIR}/plugins" -name '*.so*' -type f 2>/dev/null || true)

    sort -u "${tmpfile}" | while read -r dep; do
        if [[ -n "${dep}" && -f "${dep}" ]]; then
            cp -L "${dep}" "${dest_dir}/"
            echo "  [lib] $(basename "${dep}")"
        fi
    done

    # 第二遍扫描：设置 LD_LIBRARY_PATH（含 third_party）后重新解析传递依赖
    # libbrpc 依赖 libleveldb, libgflags，这些不在系统路径中时需从 third_party 收集
    local tmpfile2 saved_ld="${LD_LIBRARY_PATH:-}"
    tmpfile2="$(mktemp)"
    local tp_libs="${ROOT_DIR}/third_party/libs/${ARCH}"
    export LD_LIBRARY_PATH="${dest_dir}:${tp_libs}/leveldb:${tp_libs}/gflag:${tp_libs}/openssl:${tp_libs}/protobuf:${tp_libs}/brpc:${tp_libs}/yaml-cpp:${tp_libs}/zlib:${LD_LIBRARY_PATH:-}"
    for sofile in "${dest_dir}"/*.so*; do
        [[ -f "${sofile}" ]] || continue
        ldd "${sofile}" 2>/dev/null \
            | awk '/=>/ {print $3}' \
            | while read -r dep; do
                case "${dep}" in
                    /usr/lib/*|/lib/*|/lib64/*|*ld-linux*|linux-vdso*|"") continue ;;
                esac
                if [[ -n "${dep}" ]] && [[ -f "${dep}" ]] && [[ ! -f "${dest_dir}/$(basename "${dep}")" ]]; then
                    cp -L "${dep}" "${dest_dir}/"
                    echo "  [lib] $(basename "${dep}") (transitive)"
                fi
            done
    done
    LD_LIBRARY_PATH="${saved_ld}"
    rm -f "${tmpfile2}"

    rm -f "${tmpfile}"
}

# 自动发现构建目录中的所有插件
discover_plugins() {
    find "${BUILD_DIR}/plugins" -name 'plugin.yaml' -type f 2>/dev/null | while read -r manifest; do
        dirname "${manifest}"
    done | sort -u
}

# ---------------------------------------------------------------------------
# 打包：分布式模式
# ---------------------------------------------------------------------------
package_distributed() {
    local BIN_DIR="${BUILD_DIR}"
    local MASTER_BIN="${BIN_DIR}/src/master/dcp_master"
    local WORKER_BIN="${BIN_DIR}/src/worker/dcp_worker"

    echo "=== 打包：分布式模式 (${MODE}) ==="

    require_file "${MASTER_BIN}" "dcp_master"
    require_file "${WORKER_BIN}" "dcp_worker"

    local PACKAGE_NAME="dcp-${PACKAGE_VERSION}-${MODE}-${ARCH}"
    local STAGE_DIR="${DIST_ROOT}/stage/${PACKAGE_NAME}"

    rm -rf "${STAGE_DIR}"
    mkdir -p "${STAGE_DIR}"/{bin,libexec,lib,conf,plugins}

    # --- 二进制 ---
    echo "--- 二进制 ---"
    cp "${MASTER_BIN}" "${STAGE_DIR}/bin/"
    cp "${WORKER_BIN}" "${STAGE_DIR}/bin/"
    echo "  dcp_master"
    echo "  dcp_worker"

    # PluginHost（框架内部二进制，仅 Worker posix_spawn 调用）
    local PLUGIN_HOST="${BIN_DIR}/bin/dcp_PluginHost"
    if [[ -f "${PLUGIN_HOST}" ]]; then
        cp "${PLUGIN_HOST}" "${STAGE_DIR}/libexec/"
        echo "  dcp_PluginHost (libexec)"
    else
        echo "  注意: dcp_PluginHost 未构建，跳过"
    fi

    # --- 插件 ---
    echo "--- 插件 ---"
    local plugin_count=0
    while IFS= read -r plugin_dir; do
        [[ -z "${plugin_dir}" ]] && continue
        local plugin_id
        plugin_id="$(basename "${plugin_dir}")"
        local target="${STAGE_DIR}/plugins/${plugin_id}"
        mkdir -p "${target}"

        # 复制 plugin.yaml
        if [[ -f "${plugin_dir}/plugin.yaml" ]]; then
            cp "${plugin_dir}/plugin.yaml" "${target}/"
        fi

        # 复制 lib/ 目录（插件 .so 文件）
        if [[ -d "${plugin_dir}/lib" ]]; then
            cp -r "${plugin_dir}/lib" "${target}/"
        fi

        # 复制 bin/ 目录（插件可执行文件，如果有）
        if [[ -d "${plugin_dir}/bin" ]]; then
            cp -r "${plugin_dir}/bin" "${target}/"
        fi

        echo "  ${plugin_id}"
        plugin_count=$((plugin_count + 1))
    done < <(discover_plugins)

    if [[ ${plugin_count} -eq 0 ]]; then
        echo "  警告: 未发现任何插件（build/${MODE}/plugins/ 下无 plugin.yaml）"
    fi

    # --- 共享库依赖 ---
    echo "--- 共享库依赖 ---"
    local -a all_bins=("${MASTER_BIN}" "${WORKER_BIN}" "${PLUGIN_HOST}")
    collect_and_copy_deps "${STAGE_DIR}/lib" "${all_bins[@]}"

    # --- 配置文件 ---
    echo "--- 配置文件 ---"
    local -a dist_configs=("workers.list" "dcp.yaml")
    for cfg in "${dist_configs[@]}"; do
        local src="${ROOT_DIR}/config/${cfg}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/conf/"
            echo "  ${cfg}"
        else
            echo "  警告: 配置文件不存在: ${cfg}"
        fi
    done

    # --- 诊断工具 ---
    if [[ -f "${ROOT_DIR}/bin/dcp-diag-so.sh" ]]; then
        cp "${ROOT_DIR}/bin/dcp-diag-so.sh" "${STAGE_DIR}/bin/"
        chmod +x "${STAGE_DIR}/bin/dcp-diag-so.sh"
        echo "  dcp-diag-so.sh"
    fi

    # --- 文档 ---
    if [[ -d "${ROOT_DIR}/docs" ]]; then
        cp -r "${ROOT_DIR}/docs" "${STAGE_DIR}/"
        echo "  docs/ (参考文档)"
    fi

    # --- README ---
    if [[ -f "${ROOT_DIR}/config/README.txt" ]]; then
        cp "${ROOT_DIR}/config/README.txt" "${STAGE_DIR}/README.txt"
    fi

    # --- 打包 ---
    local bin_count
    bin_count="$(ls "${STAGE_DIR}/bin/" "${STAGE_DIR}/libexec/" 2>/dev/null | wc -l)"

    mkdir -p "${DIST_ROOT}"
    local TARBALL="${DIST_ROOT}/${PACKAGE_NAME}.tar.gz"
    rm -f "${TARBALL}"
    tar -czf "${TARBALL}" -C "${DIST_ROOT}/stage" "${PACKAGE_NAME}"
    rm -rf "${STAGE_DIR}"

    echo ""
    echo "打包完成: ${TARBALL}"
    echo "  模式: 分布式"
    echo "  二进制: ${bin_count} 个"
    echo "  插件: ${plugin_count} 个"
}

# ---------------------------------------------------------------------------
# 打包：单机模式
# ---------------------------------------------------------------------------
package_standalone() {
    local BIN_DIR="${BUILD_DIR}"
    local STANDALONE_BIN="${BIN_DIR}/src/standalone/dcp_standalone"
    local GENERIC_PLUGIN="${BIN_DIR}/lib/libdcp_generic_plugin.so"

    echo "=== 打包：单机模式 (${MODE}) ==="

    require_file "${STANDALONE_BIN}" "dcp_standalone"

    local PACKAGE_NAME="dcp-standalone-${PACKAGE_VERSION}-${MODE}-${ARCH}"
    local STAGE_DIR="${DIST_ROOT}/stage/${PACKAGE_NAME}"

    rm -rf "${STAGE_DIR}"
    mkdir -p "${STAGE_DIR}"/{bin,lib,conf,plugins}

    # --- 二进制 ---
    echo "--- 二进制 ---"
    cp "${STANDALONE_BIN}" "${STAGE_DIR}/bin/"
    echo "  dcp_standalone"

    # PluginHost（libexec/ 下，供插件独立进程模式使用）
    local PLUGIN_HOST="${BIN_DIR}/bin/dcp_PluginHost"
    if [[ -f "${PLUGIN_HOST}" ]]; then
        mkdir -p "${STAGE_DIR}/libexec"
        cp "${PLUGIN_HOST}" "${STAGE_DIR}/libexec/"
        echo "  dcp_PluginHost (libexec)"
    fi

    # --- Generic Plugin 库 ---
    if [[ -f "${GENERIC_PLUGIN}" ]]; then
        cp "${GENERIC_PLUGIN}" "${STAGE_DIR}/lib/"
        echo "  libdcp_generic_plugin.so"
    fi

    # --- 插件 ---
    echo "--- 插件 ---"
    local plugin_count=0
    while IFS= read -r plugin_dir; do
        [[ -z "${plugin_dir}" ]] && continue
        local plugin_id
        plugin_id="$(basename "${plugin_dir}")"
        local target="${STAGE_DIR}/plugins/${plugin_id}"
        mkdir -p "${target}"

        # plugin.yaml
        if [[ -f "${plugin_dir}/plugin.yaml" ]]; then
            cp "${plugin_dir}/plugin.yaml" "${target}/"
        fi

        # model_info.json（如果存在）
        if [[ -f "${plugin_dir}/model_info.json" ]]; then
            cp "${plugin_dir}/model_info.json" "${target}/"
        fi

        # lib/ 目录（插件 .so 文件 — 单机模式核心）
        if [[ -d "${plugin_dir}/lib" ]]; then
            cp -r "${plugin_dir}/lib" "${target}/"
        fi

        # bin/ 目录（单机模式通常不需要独立插件进程，但仍复制）
        if [[ -d "${plugin_dir}/bin" ]]; then
            cp -r "${plugin_dir}/bin" "${target}/"
        fi

        echo "  ${plugin_id}"
        plugin_count=$((plugin_count + 1))
    done < <(discover_plugins)

    if [[ ${plugin_count} -eq 0 ]]; then
        echo "  警告: 未发现任何插件"
    fi

    # --- 共享库依赖 ---
    echo "--- 共享库依赖 ---"
    local -a all_bins=("${STANDALONE_BIN}")
    if [[ -f "${GENERIC_PLUGIN}" ]]; then
        all_bins+=("${GENERIC_PLUGIN}")
    fi
    collect_and_copy_deps "${STAGE_DIR}/lib" "${all_bins[@]}"

    # --- 配置文件 ---
    echo "--- 配置文件 ---"
    local -a sa_configs=("dcp.yaml")
    for cfg in "${sa_configs[@]}"; do
        local src="${ROOT_DIR}/config/${cfg}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/conf/"
            echo "  ${cfg}"
        else
            echo "  警告: 配置文件不存在: ${cfg}"
        fi
    done
    # catalog JSON（PluginHost 侧匹配用，若存在则打包）
    if [[ -f "${ROOT_DIR}/config/PROPOGATION.json" ]]; then
        cp "${ROOT_DIR}/config/PROPOGATION.json" "${STAGE_DIR}/conf/"
        echo "  PROPOGATION.json (catalog)"
    fi

    # --- 宿主机运行脚本 ---
    echo "--- 宿主机运行脚本 ---"
    for util in setup-host-env.sh extract-plugins.sh run-plugin.sh; do
        local src="${ROOT_DIR}/scripts/${util}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/bin/"
            chmod +x "${STAGE_DIR}/bin/${util}"
            echo "  ${util}"
        fi
    done

    # --- 包装脚本（安装后使用，自动处理 CWD + LD_LIBRARY_PATH） ---
    echo "--- 包装脚本 ---"
    cat > "${STAGE_DIR}/bin/dcp-standalone" << 'WRAPPER_STANDALONE'
#!/usr/bin/env bash
# DCP Standalone 启动包装脚本（异常崩溃自动重启）
# 环境变量:
#   DCP_NO_AUTO_RESTART=1     禁用自动重启
#   DCP_MAX_RESTART=5         最大重启次数（默认 5）
#   DCP_RESTART_DELAY_S=1      初始重启延迟秒数（指数退避，默认 1s）
set -euo pipefail
DCP_HOME="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
cd "${DCP_HOME}"
export LD_LIBRARY_PATH="${DCP_HOME}/lib:${LD_LIBRARY_PATH:-}"
"${DCP_HOME}/bin/extract-plugins.sh"

MAX_RESTART="${DCP_MAX_RESTART:-5}"
BASE_DELAY="${DCP_RESTART_DELAY_S:-1}"
restart_count=0

while true; do
    "${DCP_HOME}/bin/dcp_standalone" --config="${DCP_HOME}/conf/dcp.yaml"
    rc=$?
    if [[ "${DCP_NO_AUTO_RESTART:-0}" == "1" ]]; then
        echo "[dcp-standalone] exited with rc=${rc}, auto-restart disabled"; exit ${rc}
    fi
    if [[ ${rc} -eq 0 ]] || [[ ${rc} -eq 130 ]] || [[ ${rc} -eq 143 ]]; then
        echo "[dcp-standalone] exited with rc=${rc}, clean shutdown"; exit ${rc}
    fi
    restart_count=$((restart_count + 1))
    if [[ ${restart_count} -gt ${MAX_RESTART} ]]; then
        echo "[dcp-standalone] crashed ${restart_count} times, giving up"; exit ${rc}
    fi
    delay=$((BASE_DELAY * (2 ** (restart_count - 1))))
    [[ ${delay} -gt 60 ]] && delay=60
    echo "[dcp-standalone] crashed (rc=${rc}), restarting in ${delay}s (attempt ${restart_count}/${MAX_RESTART})"
    sleep ${delay}
done
WRAPPER_STANDALONE
    chmod +x "${STAGE_DIR}/bin/dcp-standalone"
    echo "  dcp-standalone"

    cat > "${STAGE_DIR}/bin/dcp-plugins" << 'WRAPPER_PLUGINS'
#!/usr/bin/env bash
# DCP 批量插件管理脚本
# 用法: dcp-plugins {start|stop|status|restart}
set -euo pipefail
DCP_HOME="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
cd "${DCP_HOME}"
export LD_LIBRARY_PATH="${DCP_HOME}/lib:${LD_LIBRARY_PATH:-}"

ACTION="${1:-status}"
BASE_PORT=8721
PID_DIR="${DCP_HOME}/.plugin_pids"
LOG_DIR="${DCP_HOME}/logs/plugins"
PLUGIN_HOST="${DCP_HOME}/libexec/dcp_PluginHost"
GENERIC_SO="${DCP_HOME}/lib/libdcp_generic_plugin.so"

find_plugins() {
    for d in "${DCP_HOME}/plugins"/*/; do
        [[ -d "$d" ]] || continue
        local name=$(basename "$d")
        [[ "$name" == "README.md" ]] && continue
        local lib_path=""
        if [[ -f "$d/plugin.yaml" ]]; then
            lib_path=$(grep '^library:' "$d/plugin.yaml" | sed 's/^library:[[:space:]]*//' | tr -d '"')
            [[ "$lib_path" == ./* ]] && lib_path="$d/$lib_path"
            [[ "$lib_path" != /* ]] && lib_path="$d/$lib_path"
        elif [[ -f "$d/model_info.json" ]]; then
            lib_path="${GENERIC_SO}"
        else
            continue
        fi
        [[ -f "$lib_path" ]] || continue
        echo "${name}|${d%/}|${lib_path}"
    done
}

do_start() {
    mkdir -p "${PID_DIR}" "${LOG_DIR}"
    local port=${BASE_PORT} started=0 skipped=0
    while IFS='|' read -r name base_dir lib_path; do
        [[ -z "$name" ]] && continue
        local pid_file="${PID_DIR}/${name}.pid"
        if [[ -f "$pid_file" ]]; then
            local old_pid=$(head -1 "$pid_file")
            if kill -0 "$old_pid" 2>/dev/null; then
                echo "  [skip] ${name} (pid=${old_pid})"
                skipped=$((skipped + 1)); port=$((port + 1)); continue
            fi
            rm -f "$pid_file"
        fi
        while ss -tlnp 2>/dev/null | grep -q ":${port} "; do port=$((port + 1)); done
        nohup env LD_LIBRARY_PATH="${base_dir}/lib:${DCP_HOME}/lib:${LD_LIBRARY_PATH:-}" \
            "${PLUGIN_HOST}" "0.0.0.0:${port}" -1 "${base_dir}" "${lib_path}" \
            > "${LOG_DIR}/${name}.log" 2>&1 &
        echo "${!}" > "${pid_file}"; echo "port=${port}" >> "${pid_file}"
        echo "  [${started}] ${name} port=${port} pid=${!}"
        started=$((started + 1)); port=$((port + 1))
        sleep 0.3
    done < <(find_plugins)
    echo "Summary: started=${started} skipped=${skipped}"
}

do_stop() {
    local stopped=0
    for pid_file in "${PID_DIR}"/*.pid; do
        [[ -f "$pid_file" ]] || continue
        local name=$(basename "$pid_file" .pid)
        local pid=$(head -1 "$pid_file")
        if kill -0 "$pid" 2>/dev/null; then
            echo "  stopping ${name} (pid=${pid})..."
            kill -TERM "$pid" 2>/dev/null || true
            sleep 0.5; kill -KILL "$pid" 2>/dev/null || true
            stopped=$((stopped + 1))
        fi
        rm -f "$pid_file"
    done
    echo "Stopped: ${stopped}"
}

do_status() {
    local running=0 dead=0
    for pid_file in "${PID_DIR}"/*.pid; do
        [[ -f "$pid_file" ]] || continue
        local name=$(basename "$pid_file" .pid)
        local pid=$(head -1 "$pid_file")
        local port=$(grep -oP 'port=\K\d+' "$pid_file" 2>/dev/null || echo "?")
        if kill -0 "$pid" 2>/dev/null; then
            echo "  ✅ ${name}  pid=${pid}  port=${port}"; running=$((running + 1))
        else
            echo "  ❌ ${name}  pid=${pid} (dead)"; dead=$((dead + 1))
        fi
    done
    echo "Running: ${running}  Dead: ${dead}"
}

do_watch() {
    # 守护模式：启动所有插件后持续监控，异常退出自动重启
    echo "=== DCP Plugin Watchdog ==="
    echo "Press Ctrl+C to stop"

    # 加载插件列表到内存（避免每次扫描文件系统）
    declare -A PLUGIN_BASE PLUGIN_LIB
    while IFS='|' read -r name base_dir lib_path; do
        [[ -z "$name" ]] && continue
        PLUGIN_BASE["${name}"]="${base_dir}"
        PLUGIN_LIB["${name}"]="${lib_path}"
    done < <(find_plugins)

    if [[ ${#PLUGIN_BASE[@]} -eq 0 ]]; then
        echo "No plugins found, exiting"; exit 0
    fi

    # 启动所有插件
    do_start

    # 监控循环
    trap 'echo "Watchdog stopped"; exit 0' INT TERM
    while true; do
        sleep 5
        for name in "${!PLUGIN_BASE[@]}"; do
            local pid_file="${PID_DIR}/${name}.pid"
            if [[ ! -f "$pid_file" ]]; then
                # PID 文件被误删，重启
                local port=$(find_free_port)
                local base_dir="${PLUGIN_BASE[${name}]}"
                local lib_path="${PLUGIN_LIB[${name}]}"
                echo "  [watchdog] ${name} PID file missing, restarting on port ${port}"
                nohup env LD_LIBRARY_PATH="${base_dir}/lib:${DCP_HOME}/lib:${LD_LIBRARY_PATH:-}" \
                    "${PLUGIN_HOST}" "0.0.0.0:${port}" -1 "${base_dir}" "${lib_path}" \
                    > "${LOG_DIR}/${name}.log" 2>&1 &
                echo "${!}" > "${pid_file}"; echo "port=${port}" >> "${pid_file}"
                continue
            fi
            local pid=$(head -1 "$pid_file")
            if ! kill -0 "$pid" 2>/dev/null; then
                local port=$(grep -oP 'port=\K\d+' "$pid_file" 2>/dev/null || echo "0")
                local base_dir="${PLUGIN_BASE[${name}]}"
                local lib_path="${PLUGIN_LIB[${name}]}"
                echo "  [watchdog] ${name} (pid=${pid}) died, restarting on port ${port}"
                nohup env LD_LIBRARY_PATH="${base_dir}/lib:${DCP_HOME}/lib:${LD_LIBRARY_PATH:-}" \
                    "${PLUGIN_HOST}" "0.0.0.0:${port}" -1 "${base_dir}" "${lib_path}" \
                    > "${LOG_DIR}/${name}.log" 2>&1 &
                echo "${!}" > "${pid_file}"; echo "port=${port}" >> "${pid_file}"
            fi
        done
    done
}

find_free_port() {
    local p=8721
    while ss -tlnp 2>/dev/null | grep -q ":${p} "; do p=$((p + 1)); done
    echo ${p}
}

case "${ACTION}" in
    start)   do_start ;;
    stop)    do_stop ;;
    status)  do_status ;;
    restart) do_stop; sleep 1; do_start ;;
    watch)   do_watch ;;
    *)       echo "Usage: $0 {start|stop|status|restart|watch}"; exit 1 ;;
esac
WRAPPER_PLUGINS
    chmod +x "${STAGE_DIR}/bin/dcp-plugins"
    echo "  dcp-plugins"

    # --- plugin_zips 目录（空目录占位，用户放入 ZIP 插件包） ---
    mkdir -p "${STAGE_DIR}/plugin_zips"
    echo "  plugin_zips/ (empty)"

    # --- 安装/卸载脚本（包自包含，无需源码仓库） ---
    for util in install.sh uninstall.sh; do
        local src="${ROOT_DIR}/scripts/${util}"
        if [[ -f "${src}" ]]; then
            cp "${src}" "${STAGE_DIR}/"
            chmod +x "${STAGE_DIR}/${util}"
            echo "  ${util}"
        fi
    done

    # --- 诊断工具 ---
    if [[ -f "${ROOT_DIR}/bin/dcp-diag-so.sh" ]]; then
        cp "${ROOT_DIR}/bin/dcp-diag-so.sh" "${STAGE_DIR}/bin/"
        chmod +x "${STAGE_DIR}/bin/dcp-diag-so.sh"
        echo "  dcp-diag-so.sh"
    fi

    # --- 文档 ---
    if [[ -d "${ROOT_DIR}/docs" ]]; then
        cp -r "${ROOT_DIR}/docs" "${STAGE_DIR}/"
        echo "  docs/ (参考文档)"
    fi

    # --- README ---
    if [[ -f "${ROOT_DIR}/config/README.txt" ]]; then
        cp "${ROOT_DIR}/config/README.txt" "${STAGE_DIR}/README.txt"
    fi

    # --- 打包 ---
    mkdir -p "${DIST_ROOT}"
    local TARBALL="${DIST_ROOT}/${PACKAGE_NAME}.tar.gz"
    rm -f "${TARBALL}"
    tar -czf "${TARBALL}" -C "${DIST_ROOT}/stage" "${PACKAGE_NAME}"
    rm -rf "${STAGE_DIR}"

    echo ""
    echo "打包完成: ${TARBALL}"
    echo "  模式: 单机"
    echo "  插件: ${plugin_count} 个"
}

# ---------------------------------------------------------------------------
# 主流程
# ---------------------------------------------------------------------------

# 解析模式参数
if [[ $# -lt 1 ]]; then
    usage
fi

PACKAGE_MODE="$1"
shift

case "${PACKAGE_MODE}" in
    distributed|standalone) ;;
    *) usage ;;
esac

# 解析构建类型
MODE="${1:-release}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"
case "${MODE}" in
    debug|release) ;;
    *) usage ;;
esac

BUILD_DIR="${ROOT_DIR}/build/${MODE}"

# 读取版本号
PACKAGE_VERSION="dev"
PACKAGE_VERSION="$(cat "${ROOT_DIR}/VERSION" 2>/dev/null | tr -d '[:space:]' || echo 'dev')"

# 检查构建目录
if [[ ! -d "${BUILD_DIR}" ]]; then
    echo "错误: 构建目录不存在: ${BUILD_DIR}" >&2
    echo "请先运行 ./bin/build.sh ${MODE}" >&2
    exit 1
fi

# 分发到对应打包函数
case "${PACKAGE_MODE}" in
    distributed) package_distributed ;;
    standalone)  package_standalone ;;
esac

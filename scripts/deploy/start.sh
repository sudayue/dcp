#!/usr/bin/env bash
# =============================================================================
# DCP 启动脚本（安装后使用）
# =============================================================================
# 自检测安装位置，自动设置 CWD + LD_LIBRARY_PATH + 预解压 ZIP。
# Standalone 模式支持异常崩溃自动重启。
#
# 用法:
#   start.sh          本机启动 Master + Worker（分布式）
#   start.sh m        仅启动 Master
#   start.sh w        仅启动 Worker
#   start.sh s        启动 Standalone（自动重启 + 预解压）
#
# 环境变量:
#   DCP_PORT              覆盖 conf/dcp.yaml 中的 standalone.port（临时文件，不修改配置）
#   DCP_HOME              安装前缀（默认自检测脚本所在位置）
#   DCP_NO_AUTO_RESTART   设为 1 禁用 Standalone 自动重启
#   DCP_MAX_RESTART       最大重启次数（默认 5）
#   DCP_RESTART_DELAY_S   初始重启延迟秒数（指数退避，默认 1s）
# =============================================================================

set -euo pipefail

# 自检测安装位置
if [[ -n "${DCP_HOME:-}" ]]; then
    PREFIX="${DCP_HOME}"
else
    PREFIX="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"
fi

cd "${PREFIX}"
export LD_LIBRARY_PATH="${PREFIX}/lib:${LD_LIBRARY_PATH:-}"
MODE="${1:-}"

# ------------------------------------------------------------------
# 分布式模式
# ------------------------------------------------------------------
if [[ -z "${MODE}" ]]; then
    "${PREFIX}/bin/dcp_master" &
    echo "master started (pid $!)"
    "${PREFIX}/bin/dcp_worker" &
    echo "worker started (pid $!)"
    wait
    exit 0
fi

case "${MODE}" in
    m|master)
        exec "${PREFIX}/bin/dcp_master"
        ;;
    w|worker)
        exec "${PREFIX}/bin/dcp_worker"
        ;;
    s|standalone)
        # 预解压 ZIP（幂等，已解压的秒级跳过）
        if [[ -x "${PREFIX}/bin/extract-plugins.sh" ]]; then
            "${PREFIX}/bin/extract-plugins.sh"
        fi

        # 端口覆盖：DCP_PORT 环境变量优先于 dcp.yaml 中的配置
        local config_path="${PREFIX}/conf/dcp.yaml"
        if [[ -n "${DCP_PORT:-}" ]]; then
            local tmp_config="${PREFIX}/conf/.dcp.yaml.tmp"
            sed "s/port: [0-9]*/port: ${DCP_PORT}/" "${config_path}" > "${tmp_config}"
            config_path="${tmp_config}"
            echo "[start.sh] DCP_PORT=${DCP_PORT}, using temporary config"
        fi

        # 如果 DCP_NO_AUTO_RESTART=1（由 systemd 设置），跳过内部重启循环
        # systemd 的 Restart=on-failure 接管崩溃恢复
        # 注意：不使用 exec，改用 trap 确保临时配置文件在退出前被清理
        if [[ "${DCP_NO_AUTO_RESTART:-0}" == "1" ]]; then
            # 注册退出清理（临时配置文件的清理）
            if [[ "${config_path}" != "${PREFIX}/conf/dcp.yaml" ]]; then
                trap 'rm -f "${config_path}"' EXIT
            fi
            "${PREFIX}/bin/dcp_standalone" --config="${config_path}"
            rc=$?
            echo "[start.sh] exited rc=${rc}, auto-restart disabled"
            exit ${rc}
        fi

        # 自动重启循环（非 systemd 环境的兜底方案）
        MAX_RESTART="${DCP_MAX_RESTART:-5}"
        BASE_DELAY="${DCP_RESTART_DELAY_S:-1}"
        restart_count=0

        while true; do
            "${PREFIX}/bin/dcp_standalone" --config="${config_path}"
            rc=$?
            # 正常退出：0=干净退出, 130=SIGINT, 143=SIGTERM
            if [[ ${rc} -eq 0 ]] || [[ ${rc} -eq 130 ]] || [[ ${rc} -eq 143 ]]; then
                echo "[start.sh] exited rc=${rc}, clean shutdown"
                exit ${rc}
            fi

            restart_count=$((restart_count + 1))
            if [[ ${restart_count} -gt ${MAX_RESTART} ]]; then
                echo "[start.sh] crashed ${restart_count} times, giving up"
                exit ${rc}
            fi

            delay=$((BASE_DELAY * (2 ** (restart_count - 1))))
            [[ ${delay} -gt 60 ]] && delay=60
            echo "[start.sh] crashed (rc=${rc}), restarting in ${delay}s (${restart_count}/${MAX_RESTART})"
            sleep ${delay}
        done
        ;;
    *)
        echo "用法: $0 [m|w|s]  (默认: m+w 分布式)" >&2
        exit 1
        ;;
esac

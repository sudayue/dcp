#!/usr/bin/env bash
# =============================================================================
# DCP 启动脚本（安装后使用）
# =============================================================================
# 自检测安装位置，自动设置 CWD + LD_LIBRARY_PATH + 预解压 ZIP。
# Standalone 模式支持异常崩溃自动重启（systemd 环境下由 Restart=on-failure 接管）。
#
# 用法:
#   start.sh          本机启动 Master + Worker（分布式）
#   start.sh m        仅启动 Master
#   start.sh w        仅启动 Worker
#   start.sh s        启动 Standalone（自动重启 + 预解压）
#
# 环境变量:
#   DCP_NO_AUTO_RESTART   设为 1 禁用 Standalone 自动重启（systemd 应设此值）
# =============================================================================

set -euo pipefail

# ------------------------------------------------------------------
# 自检测安装位置
# ------------------------------------------------------------------
PREFIX="$(cd "$(dirname "$(readlink -f "$0")")/.." && pwd)"

# 校验安装目录
if [[ ! -f "${PREFIX}/conf/dcp.yaml" ]]; then
    echo "错误: 未找到配置文件 ${PREFIX}/conf/dcp.yaml" >&2
    echo "请确认 DCP 已正确安装到此目录" >&2
    exit 1
fi

cd "${PREFIX}"
export LD_LIBRARY_PATH="${PREFIX}/lib:${LD_LIBRARY_PATH:-}"
MODE="${1:-}"

# --help
if [[ "${MODE}" == "-h" ]] || [[ "${MODE}" == "--help" ]]; then
    cat <<'EOF'
用法: dcpctl start <角色>

角色:
  standalone  启动 Standalone（自动重启 + 预解压 ZIP）
  master      启动 Master 进程
  worker      启动 Worker 进程
  (无参数)    启动 Master + Worker（分布式模式）

环境变量:
  DCP_NO_AUTO_RESTART   设为 1 禁用崩溃自动重启（systemd 应设此值）

示例:
  dcpctl start standalone
  dcpctl start master
  DCP_MAX_RESTART=3 dcpctl start standalone
EOF
    exit 0
fi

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
        # 预解压 ZIP 插件包（幂等，已解压的秒级跳过）
        if [[ -x "${PREFIX}/bin/extract-plugins.sh" ]]; then
            "${PREFIX}/bin/extract-plugins.sh"
        fi

        CONFIG="${PREFIX}/conf/dcp.yaml"

        # 插件进程由 dcp-plugins 脚本管理，不在此启动
        echo "[start.sh] 插件进程请使用 dcp-plugins start 单独拉起"

        # systemd 模式：禁用内部重启循环，由 Restart=on-failure 接管
        if [[ "${DCP_NO_AUTO_RESTART:-0}" == "1" ]]; then
            exec "${PREFIX}/bin/dcp_standalone" --config="${CONFIG}"
        fi

        # 自动重启循环（非 systemd 环境的兜底方案）
        MAX_RESTART=5
        restart_count=0

        echo "[start.sh] Standalone 启动中（崩溃自动重启，最多 ${MAX_RESTART} 次）"

        while true; do
            "${PREFIX}/bin/dcp_standalone" --config="${CONFIG}"
            rc=$?
            # 正常退出码：0=干净退出, 130=SIGINT, 143=SIGTERM
            if [[ ${rc} -eq 0 ]] || [[ ${rc} -eq 130 ]] || [[ ${rc} -eq 143 ]]; then
                echo "[start.sh] exited rc=${rc}, clean shutdown"
                exit ${rc}
            fi

            restart_count=$((restart_count + 1))
            if [[ ${restart_count} -gt ${MAX_RESTART} ]]; then
                echo "[start.sh] crashed ${restart_count} times, giving up"
                exit ${rc}
            fi

            # 指数退避（1s, 2s, 4s, 8s, ...），上限 60s
            delay=$((1 << (restart_count - 1)))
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

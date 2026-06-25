#!/usr/bin/env bash
#
# DCP 停止脚本
# 停止当前安装前缀下的所有 DCP 进程。
# 优先通过 systemctl 停止 systemd 服务，兜底使用 pkill。
#
# 环境变量:
#   DCP_HOME  安装前缀（默认 /usr/local/dcp）
#
PREFIX="${DCP_HOME:-/usr/local/dcp}"

# 如果 systemd 正在管理这些服务，优先使用 systemctl 优雅停止
if command -v systemctl &>/dev/null; then
    systemctl stop dcp-plugins.service 2>/dev/null || true
    systemctl stop dcp-standalone.service 2>/dev/null || true
fi

# 兜底：pkill 直接杀进程（处理非 systemd 环境或 systemctl 失败的情况）
pkill -f "${PREFIX}/bin/dcp_" || true
pkill -f "${PREFIX}/libexec/dcp_" || true
echo "dcp stopped"

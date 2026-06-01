#!/usr/bin/env bash
#
# DCP 停止脚本
# 停止当前安装前缀下的所有 DCP 进程。
#
# 环境变量:
#   DCP_HOME  安装前缀（默认 /usr/local/dcp）
#
PREFIX="${DCP_HOME:-/usr/local/dcp}"
pkill -f "${PREFIX}/bin/dcp_" || true
pkill -f "${PREFIX}/libexec/dcp_" || true
echo "dcp stopped"

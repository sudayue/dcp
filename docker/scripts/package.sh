#!/usr/bin/env bash
# 镜像归档与正式实例配置分别交付，不扫描或嵌入未登记插件。
set -euo pipefail
[[ $# -eq 2 ]] || { echo "用法：package.sh <镜像标签> <输出.tar.gz>" >&2; exit 2; }
[[ ! -e "$2" ]] || { echo "错误：输出归档已存在" >&2; exit 1; }
mkdir -p "$(dirname "$2")"
docker save "$1" | gzip > "$2"

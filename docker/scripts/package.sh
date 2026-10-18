#!/usr/bin/env bash
# 镜像归档与正式实例配置分别交付，不扫描或嵌入未登记插件。
set -euo pipefail
[[ $# -eq 2 ]] || { echo "用法：package.sh <镜像标签> <输出.tar.gz>" >&2; exit 2; }
[[ ! -e "$2" && ! -L "$2" ]] || { echo "错误：输出归档已存在" >&2; exit 1; }
mkdir -p "$(dirname "$2")"
temporary=$(mktemp "$2.pending.XXXXXX")
trap 'rm -f -- "$temporary"' EXIT
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
docker save "$1" | gzip > "$temporary"
# 同目录完整归档才发布；竞争创建的目标也不能被覆盖。
mv -T --no-clobber -- "$temporary" "$2"
[[ ! -e "$temporary" ]] || { echo "错误：输出归档已被其他操作创建" >&2; exit 1; }

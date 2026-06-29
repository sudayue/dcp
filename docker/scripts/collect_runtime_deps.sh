#!/bin/bash
# =============================================================================
# DCP Docker 运行时依赖收集（ldd 解析 + Conan cache 路径）
# =============================================================================
# 在 Docker builder 阶段调用：source conanrun.sh 获取 Conan cache 的 lib 路径后，
# 用 ldd 解析给定二进制/库的 NEEDED 依赖（含传递依赖），过滤系统库，复制到目标目录，
# 并清理 samefile 重复（同一 inode 的多余副本）。
#
# 与 scripts/build/package.sh 的 collect_and_copy_deps 区别：本脚本面向 Docker
# builder 阶段（conanrun.sh 在 build/<mode>/ 下，目标目录为 /opt/dcp/lib 等），
# 不处理宿主打包签名。
#
# 用法（容器内）：
#   collect_runtime_deps.sh <dest_dir> <conanrun_sh> <binary_or_so...>
# 示例：
#   collect_runtime_deps.sh /opt/dcp/lib build/release/conanrun.sh \
#       /opt/dcp/bin/dcp_standalone /opt/dcp/lib/*.so*
# =============================================================================

set -euo pipefail

DEST_DIR="${1:-}"
CONANRUN_SH="${2:-}"
shift 2 || true
BINARIES=("$@")

if [[ -z "${DEST_DIR}" || -z "${CONANRUN_SH}" ]]; then
    echo "用法: collect_runtime_deps.sh <dest_dir> <conanrun_sh> <binary_or_so...>" >&2
    exit 1
fi

mkdir -p "${DEST_DIR}"

# 清空 LD_LIBRARY_PATH 后 source conanrun.sh，仅保留 Conan cache 路径，
# 再把目标目录前置，确保优先解析已收集的 .so。ldd 在此环境下解析整棵依赖树（含传递依赖）。
export LD_LIBRARY_PATH=""
# shellcheck disable=SC1091
source "${CONANRUN_SH}"
export LD_LIBRARY_PATH="${DEST_DIR}:${LD_LIBRARY_PATH}"

# 系统库前缀过滤（这些由运行时基础镜像提供，无需收集）
is_system_lib() {
    case "$1" in
        /lib/ld-linux*|/lib64/ld-linux*|linux-vdso*|"") return 0 ;;
        /lib/*-linux-gnu/libc.so*|/lib/*-linux-gnu/libm.so*| \
        /lib/*-linux-gnu/libpthread.so*|/lib/*-linux-gnu/libdl.so*| \
        /lib/*-linux-gnu/librt.so*|/lib/*-linux-gnu/libstdc++.so*| \
        /lib/*-linux-gnu/libgcc_s.so*) return 0 ;;
    esac
    return 1
}

collect_once() {
    for bin in "${BINARIES[@]}"; do
        # shellcheck disable=SC2086
        [ -f "${bin}" ] || continue
        ldd "${bin}" 2>/dev/null | awk '/=>/ {print $3}' | while read -r dep; do
            if is_system_lib "${dep}"; then
                continue
            fi
            if [ -f "${dep}" ] && [ ! -f "${DEST_DIR}/$(basename "${dep}")" ]; then
                cp -vL "${dep}" "${DEST_DIR}/" 2>/dev/null || true
            fi
        done
    done
}

# 两轮：首轮收集直接依赖，第二轮在目标目录已含 .so 后再解析传递依赖。
collect_once
echo "--- 传递依赖（第二轮） ---"
collect_once

# 清理 samefile 重复（同一 inode 的多余副本）
for f in "${DEST_DIR}"/*; do
    [ -f "${f}" ] || continue
    bn=$(basename "${f}")
    find "${DEST_DIR}" -maxdepth 1 -samefile "${f}" ! -name "${bn}" -delete 2>/dev/null || true
done

echo "=== collect_runtime_deps: ${DEST_DIR} ===" && find "${DEST_DIR}" -type f | sort

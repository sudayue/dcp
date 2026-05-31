#!/usr/bin/env bash
#
# DCP 发布包构建脚本
# 输出适配当前 Master + Worker + Plugin Process 架构的 tar.gz 包
#

set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:-release}"
MODE="$(echo "${MODE}" | tr '[:upper:]' '[:lower:]')"
ARCH="$(uname -m)"
DIST_ROOT="${ROOT_DIR}/dist"
STAGE_ROOT="${DIST_ROOT}/stage"
VERSION_FILE="${ROOT_DIR}/scripts/release/VERSION"

usage() {
    cat <<'EOF'
用法:
  ./bin/package.sh [debug|release]

输出:
  dist/dcp-<version>-<mode>-<arch>.tar.gz
EOF
}

case "${MODE}" in
    debug|release) ;;
    *)
        usage
        exit 1
        ;;
esac

BUILD_DIR="${ROOT_DIR}/build/${MODE}"
PACKAGE_VERSION="dev"
if [[ -f "${VERSION_FILE}" ]]; then
    PACKAGE_VERSION="$(sed -n 's/^VERSION=//p' "${VERSION_FILE}" | head -n 1)"
fi

PACKAGE_NAME="dcp-${PACKAGE_VERSION}-${MODE}-${ARCH}"
STAGE_DIR="${STAGE_ROOT}/${PACKAGE_NAME}"
TARBALL_PATH="${DIST_ROOT}/${PACKAGE_NAME}.tar.gz"

MASTER_BIN="${BUILD_DIR}/src/master/dcp_master"
WORKER_BIN="${BUILD_DIR}/src/worker/dcp_worker"
PLUGIN_DIR="${BUILD_DIR}/plugins/bellhop"
PLUGIN_BIN="${PLUGIN_DIR}/bin/dcp_plugin_bellhop"
PLUGIN_MANIFEST="${PLUGIN_DIR}/plugin.yaml"
ALGO_LIB="${BUILD_DIR}/plugins/bellhop/libbellhop_core.so"

require_file() {
    if [[ ! -e "$1" ]]; then
        echo "缺少文件: $1" >&2
        echo "请先运行 ./bin/build.sh ${MODE}" >&2
        exit 1
    fi
}

# 复制二进制文件和算法库到 stage 目录
copy_binaries() {
    cp "${MASTER_BIN}" "${STAGE_DIR}/master/bin/"
    cp "${WORKER_BIN}" "${STAGE_DIR}/worker/bin/"
    cp "${PLUGIN_BIN}" "${STAGE_DIR}/worker/plugins/bellhop/bin/"
    cp "${PLUGIN_MANIFEST}" "${STAGE_DIR}/worker/plugins/bellhop/"
    cp "${ALGO_LIB}" "${STAGE_DIR}/worker/lib/"
}

# 复制配置文件（使用 brace expansion 合并多个文件）
copy_configs() {
    cp "${ROOT_DIR}"/config/{master.conf,worker.conf,workers*.list} "${STAGE_DIR}/config/"
}

# 复制部署脚本（使用 brace expansion 合并多个文件）
copy_deploy_scripts() {
    cp "${ROOT_DIR}"/scripts/deploy/{start_cluster.sh,stop_cluster.sh,status.sh,cluster.conf} "${STAGE_DIR}/scripts/deploy/"
}

# 复制运行时辅助脚本（run.sh 和 README.txt）
# 这些文件在代码库中单独托管，不在内联生成
copy_runtime_helpers() {
    cp "${ROOT_DIR}/src/master/run.sh" "${STAGE_DIR}/master/"
    cp "${ROOT_DIR}/src/worker/run.sh" "${STAGE_DIR}/worker/"

    # 替换 README.txt 中的占位符
    sed "s/\${PACKAGE_NAME}/${PACKAGE_NAME}/g" "${ROOT_DIR}/config/README.txt" > "${STAGE_DIR}/README.txt"

    chmod +x "${STAGE_DIR}/master/run.sh" "${STAGE_DIR}/worker/run.sh"
}

# 复制二进制依赖的动态链接库（排除系统库）
copy_dependencies() {
    local binary="$1"
    local dest_dir="$2"
    local deps
    deps="$(ldd "${binary}" 2>/dev/null | awk '/=>/ {print $3}' | grep -v '^$' | sort -u || true)"
    for dep in ${deps}; do
        # 跳过系统库路径（/usr/lib、/lib、/lib64、/usr/local/lib 等）
        case "${dep}" in
            /usr/lib/*|/lib/*|/lib64/*|linux-vdso.so*|ld-linux*)
                continue
                ;;
        esac
        # 跳过通配符匹配动态链接器
        if [[ "${dep}" == *ld-linux* ]]; then
            continue
        fi
        if [[ -f "${dep}" ]]; then
            cp -L "${dep}" "${dest_dir}/"
        fi
    done
}

# 检查构建产物是否就绪
require_file "${MASTER_BIN}"
require_file "${WORKER_BIN}"
require_file "${PLUGIN_BIN}"
require_file "${PLUGIN_MANIFEST}"
require_file "${ALGO_LIB}"
require_file "${ROOT_DIR}/config/master.conf"
require_file "${ROOT_DIR}/config/worker.conf"
require_file "${ROOT_DIR}/config/workers.list"
require_file "${ROOT_DIR}/src/master/run.sh"
require_file "${ROOT_DIR}/src/worker/run.sh"
require_file "${ROOT_DIR}/config/README.txt"

rm -rf "${STAGE_DIR}" "${TARBALL_PATH}"
mkdir -p \
    "${STAGE_DIR}/master/bin" \
    "${STAGE_DIR}/master/lib" \
    "${STAGE_DIR}/worker/bin" \
    "${STAGE_DIR}/worker/lib" \
    "${STAGE_DIR}/worker/plugins/bellhop/bin" \
    "${STAGE_DIR}/config" \
    "${STAGE_DIR}/scripts/deploy"

# 复制二进制文件、配置、部署脚本和运行时辅助文件
copy_binaries
copy_configs
copy_deploy_scripts
copy_runtime_helpers

# 复制动态链接库依赖
copy_dependencies "${MASTER_BIN}" "${STAGE_DIR}/master/lib"
copy_dependencies "${WORKER_BIN}" "${STAGE_DIR}/worker/lib"
copy_dependencies "${PLUGIN_BIN}" "${STAGE_DIR}/worker/lib"

chmod +x "${STAGE_DIR}/scripts/deploy/"*.sh

mkdir -p "${DIST_ROOT}" "${STAGE_ROOT}"
tar -czf "${TARBALL_PATH}" -C "${STAGE_ROOT}" "${PACKAGE_NAME}"

echo "package created: ${TARBALL_PATH}"

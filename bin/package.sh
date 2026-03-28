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
ALGO_LIB="${BUILD_DIR}/src/algorithm/libbellhop_core.so"

require_file() {
    if [[ ! -e "$1" ]]; then
        echo "缺少文件: $1" >&2
        echo "请先运行 ./bin/build.sh ${MODE}" >&2
        exit 1
    fi
}

copy_dependencies() {
    local binary="$1"
    local dest_dir="$2"
    local deps
    deps="$(ldd "${binary}" 2>/dev/null | awk '/=>/ {print $3}' | grep -v '^$' | sort -u || true)"
    for dep in ${deps}; do
        if [[ -f "${dep}" ]]; then
            cp -L "${dep}" "${dest_dir}/"
        fi
    done
}

write_runtime_helpers() {
    cat > "${STAGE_DIR}/master/run.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="${SCRIPT_DIR}/lib:${LD_LIBRARY_PATH:-}"
exec "${SCRIPT_DIR}/bin/dcp_master" \
  --flagfile="${SCRIPT_DIR}/../config/master.conf" \
  --port="${DCP_MASTER_PORT:-8710}" \
  "$@"
EOF

    cat > "${STAGE_DIR}/worker/run.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="${SCRIPT_DIR}/lib:${LD_LIBRARY_PATH:-}"
exec "${SCRIPT_DIR}/bin/dcp_worker" \
  --flagfile="${SCRIPT_DIR}/../config/worker.conf" \
  --master_endpoint="${DCP_MASTER_ENDPOINT:-127.0.0.1:8710}" \
  --worker_endpoint="${DCP_WORKER_ENDPOINT:-127.0.0.1:8720}" \
  --plugin_dir="${SCRIPT_DIR}/plugins" \
  --output_dir="${DCP_OUTPUT_DIR:-${SCRIPT_DIR}/../var/worker-output}" \
  "$@"
EOF

    chmod +x "${STAGE_DIR}/master/run.sh" "${STAGE_DIR}/worker/run.sh"
}

write_package_readme() {
    cat > "${STAGE_DIR}/README.txt" <<EOF
DCP release package: ${PACKAGE_NAME}

Contents:
- master/: dcp_master and runtime libraries
- worker/: dcp_worker, plugin package, runtime libraries
- config/: default gflags config
- scripts/deploy/: local install/start/stop/status scripts

Quick start after deploy:
  ./scripts/deploy/start_cluster.sh
EOF
}

require_file "${MASTER_BIN}"
require_file "${WORKER_BIN}"
require_file "${PLUGIN_BIN}"
require_file "${PLUGIN_MANIFEST}"
require_file "${ALGO_LIB}"
require_file "${ROOT_DIR}/config/master.conf"
require_file "${ROOT_DIR}/config/worker.conf"
require_file "${ROOT_DIR}/config/workers.list"

rm -rf "${STAGE_DIR}" "${TARBALL_PATH}"
mkdir -p \
    "${STAGE_DIR}/master/bin" \
    "${STAGE_DIR}/master/lib" \
    "${STAGE_DIR}/worker/bin" \
    "${STAGE_DIR}/worker/lib" \
    "${STAGE_DIR}/worker/plugins/bellhop/bin" \
    "${STAGE_DIR}/config" \
    "${STAGE_DIR}/scripts/deploy"

cp "${MASTER_BIN}" "${STAGE_DIR}/master/bin/"
cp "${WORKER_BIN}" "${STAGE_DIR}/worker/bin/"
cp "${PLUGIN_BIN}" "${STAGE_DIR}/worker/plugins/bellhop/bin/"
cp "${PLUGIN_MANIFEST}" "${STAGE_DIR}/worker/plugins/bellhop/"
cp "${ALGO_LIB}" "${STAGE_DIR}/worker/lib/"

cp "${ROOT_DIR}/config/master.conf" "${STAGE_DIR}/config/"
cp "${ROOT_DIR}/config/worker.conf" "${STAGE_DIR}/config/"
cp "${ROOT_DIR}/config/workers.list" "${STAGE_DIR}/config/"
cp "${ROOT_DIR}/scripts/deploy/start_cluster.sh" "${STAGE_DIR}/scripts/deploy/"
cp "${ROOT_DIR}/scripts/deploy/stop_cluster.sh" "${STAGE_DIR}/scripts/deploy/"
cp "${ROOT_DIR}/scripts/deploy/status.sh" "${STAGE_DIR}/scripts/deploy/"
cp "${ROOT_DIR}/scripts/deploy/cluster.conf" "${STAGE_DIR}/scripts/deploy/"

copy_dependencies "${MASTER_BIN}" "${STAGE_DIR}/master/lib"
copy_dependencies "${WORKER_BIN}" "${STAGE_DIR}/worker/lib"
copy_dependencies "${PLUGIN_BIN}" "${STAGE_DIR}/worker/lib"

if [[ -f "${ROOT_DIR}/third_party/lib/${ARCH}/brpc/libbrpc.so" ]]; then
    cp -L "${ROOT_DIR}/third_party/lib/${ARCH}/brpc/libbrpc.so" "${STAGE_DIR}/master/lib/" || true
    cp -L "${ROOT_DIR}/third_party/lib/${ARCH}/brpc/libbrpc.so" "${STAGE_DIR}/worker/lib/" || true
fi

write_runtime_helpers
write_package_readme
chmod +x "${STAGE_DIR}/scripts/deploy/"*.sh

mkdir -p "${DIST_ROOT}" "${STAGE_ROOT}"
tar -czf "${TARBALL_PATH}" -C "${STAGE_ROOT}" "${PACKAGE_NAME}"

echo "package created: ${TARBALL_PATH}"

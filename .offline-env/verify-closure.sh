#!/usr/bin/env bash
# 空缓存中按正式构建规则验收 host/build/test/transitive 的源码闭包。
set -euo pipefail

rootDir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
envDir="${rootDir}/.offline-env"
closureDir="$(mktemp -d "${TMPDIR:-/tmp}/dcp-offline-closure.XXXXXX")"
trap 'rm -rf "${closureDir}"' EXIT
export CONAN_HOME="${closureDir}/conan-home"
export DCP_OFFLINE_QUIET=1
source "${envDir}/bootstrap.sh"
cmakeVersion="$(python3 "${envDir}/runtime.py" tools)"

for buildType in Debug Release; do
    graphJson="${closureDir}/graph-${buildType}.json"
    if ! conan graph info "${rootDir}" --no-remote --build=missing \
        -pr:h "${DCP_CONAN_HOST_PROFILE}" -pr:b "${DCP_CONAN_BUILD_PROFILE}" \
        --lockfile "${DCP_CONAN_LOCKFILE}" --lockfile-partial \
        -s:h "build_type=${buildType}" -f json --out-file "${graphJson}" >/dev/null; then
        echo "错误: 空缓存下 Conan 无法离线解析 ${buildType} 完整依赖图。" >&2
        exit 1
    fi
    python3 "${envDir}/runtime.py" graph "${graphJson}" "${envDir}/cache/Manifest.json" "${cmakeVersion}"
done
echo "离线依赖闭包验收通过（空缓存、禁用全部 remote、Debug/Release 完整图）。"

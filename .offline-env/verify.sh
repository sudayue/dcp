#!/usr/bin/env bash
# 校验离线构建环境的完整性与敏感文件边界。
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ENV_DIR="${ROOT_DIR}/.offline-env"

for requiredFile in \
    bootstrap.sh \
    bin/conan \
    SHA256SUMS \
    profiles/linux-gcc \
    profiles/linux-gcc-release; do
    if [[ ! -f "${ENV_DIR}/${requiredFile}" ]]; then
        echo "错误: 缺少 ${requiredFile}" >&2
        exit 1
    fi
done

if ! find "${ENV_DIR}/conan" -maxdepth 1 -type f -name 'conan-2.29.1-*.whl' | grep . >/dev/null; then
    echo "错误: 缺少 Conan 2.29.1 wheel。" >&2
    exit 1
fi

mapfile -t SOURCE_ARCHIVES < <(find "${ENV_DIR}/cache/sources" -maxdepth 1 -type f -name '*.tgz' | sort)
if [[ ${#SOURCE_ARCHIVES[@]} -eq 0 ]]; then
    echo "错误: 未找到任何 Conan source cache 归档。" >&2
    exit 1
fi

# 静态入口检查：根 conanfile.py 的 requires + test_requires 是 direct dependency 权威清单。
# 不做固定数量判断，逐个确认 recipe（归档内）、source 归档、SHA256SUMS 覆盖均存在。
mapfile -t DIRECT_DEPENDENCIES < <(python3 - "${ROOT_DIR}/conanfile.py" <<'PY'
import re
import sys

content = open(sys.argv[1], encoding="utf-8").read()
for block in re.finditer(r'^\s*(?:test_)?requires\s*=\s*\((.*?)\)', content, re.S | re.M):
    for match in re.finditer(r'"([A-Za-z0-9_.\-]+)/([A-Za-z0-9_.\-]+)"', block.group(1)):
        print(f"{match.group(1)}/{match.group(2)}")
PY
)
if [[ ${#DIRECT_DEPENDENCIES[@]} -eq 0 ]]; then
    echo "错误: 未能从 conanfile.py 解析 requires/test_requires。" >&2
    exit 1
fi

for dependency in "${DIRECT_DEPENDENCIES[@]}"; do
    depName="${dependency%%/*}"
    depVersion="${dependency#*/}"
    depArchive="${ENV_DIR}/cache/sources/${depName}-${depVersion}.tgz"
    if [[ ! -f "${depArchive}" ]]; then
        echo "错误: conanfile.py 声明的 direct dependency ${dependency} 缺少 source 归档 cache/sources/${depName}-${depVersion}.tgz。" >&2
        exit 1
    fi
    if ! grep -qF "cache/sources/${depName}-${depVersion}.tgz" "${ENV_DIR}/SHA256SUMS"; then
        echo "错误: ${dependency} 的 source 归档未被 SHA256SUMS 覆盖。" >&2
        exit 1
    fi
    if ! tar -tzf "${depArchive}" | grep -E '(^|/)e/conanfile\.py$' >/dev/null; then
        echo "错误: ${dependency} 的 source 归档缺少 recipe（conanfile.py）。" >&2
        exit 1
    fi
done

for sourceArchive in "${SOURCE_ARCHIVES[@]}"; do
    ARCHIVE_MEMBERS="$(tar -tzf "${sourceArchive}")"
    if grep -E '(^b/|^[^/]+/p/.*\.(so|a|dll|dylib)(/|$))' <<< "${ARCHIVE_MEMBERS}" >/dev/null; then
        echo "错误: source cache 不应包含 Conan binary package: ${sourceArchive}" >&2
        exit 1
    fi
    if grep -E '(^|/)(credentials\.json|auth\.json|remotes\.json)$' <<< "${ARCHIVE_MEMBERS}" >/dev/null; then
        echo "错误: source cache 包含禁止分发的 Conan 配置文件: ${sourceArchive}" >&2
        exit 1
    fi
done

(
    cd "${ENV_DIR}"
    sha256sum -c SHA256SUMS
)

if find "${ENV_DIR}" \
    \( -path "${ENV_DIR}/venv" \
       -o -path "${ENV_DIR}/python-site" \
       -o -path "${ENV_DIR}/conan-home" \
       -o -path "${ENV_DIR}/conan-home.staging.*" \
       -o -path "${ENV_DIR}/conan-home.old.*" \) -prune \
    -o -type f \
    \( -name credentials.json -o -name auth.json -o -name remotes.json \) \
    -print | grep . >/dev/null; then
    echo "错误: .offline-env 包含禁止分发的 Conan 配置文件。" >&2
    exit 1
fi

PACKAGE_SIZE_BYTES="$(
    find "${ENV_DIR}" \
        \( -path "${ENV_DIR}/venv" \
           -o -path "${ENV_DIR}/python-site" \
           -o -path "${ENV_DIR}/conan-home" \
           -o -path "${ENV_DIR}/conan-home.staging.*" \
           -o -path "${ENV_DIR}/conan-home.old.*" \) -prune \
        -o -type f -printf '%s\n' |
        awk '{ total += $1 } END { print total + 0 }'
)"
MAX_PACKAGE_SIZE_BYTES=$((512 * 1024 * 1024))
if (( PACKAGE_SIZE_BYTES >= MAX_PACKAGE_SIZE_BYTES )); then
    echo "错误: .offline-env 分发内容达到 ${PACKAGE_SIZE_BYTES} 字节，超过 512 MiB。" >&2
    exit 1
fi

echo "分发内容大小: ${PACKAGE_SIZE_BYTES} 字节"
echo "离线构建环境静态校验通过。"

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
if [[ ${#SOURCE_ARCHIVES[@]} -ne 14 ]]; then
    echo "错误: 预期 14 个 Conan source cache，实际 ${#SOURCE_ARCHIVES[@]} 个。" >&2
    exit 1
fi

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

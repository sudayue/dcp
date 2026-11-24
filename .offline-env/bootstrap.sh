#!/usr/bin/env bash
# 恢复受控源码缓存；source 时把同一环境交给后续构建入口。
set -euo pipefail

_DcpOfflineBootstrap()
{
    local envDir rootDir expectedConan candidate systemConan="" pythonSite=""
    local cmakeVersion cacheDigest cacheHome stagingHome marker currentDigest="" preparationDigest inheritedLease=false
    local preparationMarker needsPrepare=false exclusiveLease=false
    local quiet="${DCP_OFFLINE_QUIET:-0}" needsRestore=false
    envDir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)" || return 1
    rootDir="$(cd "${envDir}/.." && pwd)" || return 1
    expectedConan="$(cat "${rootDir}/conan/CONAN_VERSION")" || return 1
    [[ "${1:-}" != "--quiet" ]] || quiet=1

    if ! command -v python3 >/dev/null 2>&1; then
        echo "错误: 缺少系统工具 python3。" >&2
        return 1
    fi
    cmakeVersion="$(python3 "${envDir}/runtime.py" tools)" || return 1
    "${envDir}/verify.sh" >/dev/null || return 1

    # PATH 中可能已有本项目 shim，不能把它选成系统 Conan 后递归调用。
    while IFS= read -r candidate; do
        [[ "$(readlink -f "${candidate}")" != "${envDir}/bin/conan" ]] || continue
        if [[ "$("${candidate}" --version 2>/dev/null || true)" == "Conan version ${expectedConan}" ]]; then
            systemConan="$(readlink -f "${candidate}")"
            break
        fi
    done < <(type -a -p conan 2>/dev/null || true)

    if [[ -z "${systemConan}" ]]; then
        local pythonVersion pythonImplementation pythonArch pythonStaging
        read -r pythonVersion pythonImplementation pythonArch < <(
            python3 -c 'import platform, sys; print(f"{sys.version_info.major}.{sys.version_info.minor}", platform.python_implementation(), platform.machine())'
        )
        case "${pythonVersion}:${pythonImplementation}:${pythonArch}" in
            3.1[0-4]:CPython:x86_64|3.1[0-4]:CPython:amd64) ;;
            *)
                echo "错误: 未找到 Conan ${expectedConan}；备用 wheels 仅支持 Linux x86_64 CPython 3.10-3.14。" >&2
                return 1
                ;;
        esac
        pythonSite="${envDir}/python-site-${pythonVersion}"
        export DCP_SYSTEM_CONAN=""
        export DCP_OFFLINE_PYTHON_SITE="${pythonSite}"
        if [[ "$("${envDir}/bin/conan" --version 2>/dev/null || true)" != "Conan version ${expectedConan}" ]]; then
            if ! python3 -m pip --version >/dev/null 2>&1; then
                echo "错误: 未找到 Conan ${expectedConan}，且 Python 缺少备用安装所需的 pip。" >&2
                return 1
            fi
            pythonStaging="$(mktemp -d "${pythonSite}.staging.XXXXXX")" || return 1
            if ! python3 -m pip install --disable-pip-version-check --no-index \
                --target="${pythonStaging}" --find-links="${envDir}/conan" \
                --find-links="${envDir}/conan/python-deps" "conan==${expectedConan}"; then
                echo "错误: 离线 Conan 安装失败，暂存目录保留在 ${pythonStaging}。" >&2
                return 1
            fi
            if [[ "$(DCP_OFFLINE_PYTHON_SITE="${pythonStaging}" "${envDir}/bin/conan" --version)" != "Conan version ${expectedConan}" ]]; then
                echo "错误: 备用 Conan 安装后的版本不匹配。" >&2
                return 1
            fi
            if [[ -e "${pythonSite}" ]]; then
                mv "${pythonSite}" "${pythonSite}.backup.${pythonStaging##*.}" || return 1
            fi
            mv "${pythonStaging}" "${pythonSite}" || return 1
        fi
    fi
    export DCP_SYSTEM_CONAN="${systemConan}"
    export DCP_OFFLINE_PYTHON_SITE="${pythonSite}"
    export PATH="${envDir}/bin:${PATH}"

    if [[ -n "${CONAN_HOME:-}" ]]; then
        cacheHome="$(python3 -c 'import os, sys; print(os.path.abspath(sys.argv[1]))' "${CONAN_HOME}")" || return 1
    else
        # 不迁移或删除旧版 conan-home，保留已有本机缓存。
        cacheHome="${envDir}/conan-home-v2"
    fi
    if [[ -L "${cacheHome}" || ( -e "${cacheHome}" && ! -d "${cacheHome}" ) ]]; then
        echo "错误: Conan home 必须是普通目录: ${cacheHome}" >&2
        return 1
    fi
    cacheDigest="$(python3 "${envDir}/runtime.py" digest "${envDir}/SHA256SUMS")" || return 1
    cacheHome="$(python3 -c 'import pathlib,sys; print(pathlib.Path(sys.argv[1]).resolve())' "${cacheHome}")" || return 1
    source "${envDir}/cache-lease.sh"
    if [[ "${DCP_CONAN_LEASE_HOME:-}" == "${cacheHome}" && -n "${DCP_CONAN_LEASE_FD:-}" ]] &&
        { true <&"${DCP_CONAN_LEASE_FD}"; } 2>/dev/null; then
        inheritedLease=true
    fi
    DcpAcquireCacheLease "${cacheHome}" shared || return 1
    preparationDigest="$(python3 "${envDir}/runtime.py" preparation-digest "${rootDir}" "${cmakeVersion}")" || return 1
    preparationMarker="${cacheHome}/.offline-env-preparation.sha256"
    marker="${cacheHome}/.offline-env-cache.sha256"
    if [[ -f "${marker}" ]]; then
        currentDigest="$(tr -d '[:space:]' < "${marker}")"
    fi
    # 标记或数据库已要求恢复时，不再运行现有缓存核验，保持原来的短路顺序。
    if [[ "${DCP_OFFLINE_RESET:-0}" == 1 || "${currentDigest}" != "${cacheDigest}" ||
          ! -f "${cacheHome}/p/cache.sqlite3" ]]; then
        needsRestore=true
    elif ! CONAN_HOME="${cacheHome}" python3 "${envDir}/runtime.py" cache \
        "${envDir}/cache/Manifest.json" >/dev/null 2>&1; then
        needsRestore=true
    fi
    [[ -f "${preparationMarker}" && "$(cat "${preparationMarker}")" == "${preparationDigest}" ]] || needsPrepare=true
    if [[ "${needsRestore}" == true || "${needsPrepare}" == true ]]; then
        if [[ "${inheritedLease}" == true ]]; then
            echo "错误：活跃会话的 Conan 缓存需要更新，请结束使用租约后重新自举。" >&2
            return 1
        fi
        # flock 转换不保证原子性；取得写锁后重新核对，不重复发布另一进程已完成的缓存。
        flock -x "${DCP_CONAN_LEASE_FD}" || return 1
        exclusiveLease=true
        if [[ -f "${preparationMarker}" && "$(cat "${preparationMarker}")" == "${preparationDigest}" ]]; then
            needsPrepare=false
        else
            needsPrepare=true
        fi
        needsRestore=false
        if [[ "${DCP_OFFLINE_RESET:-0}" == 1 || ! -f "${marker}" ||
              "$(cat "${marker}")" != "${cacheDigest}" ||
              ! -f "${cacheHome}/p/cache.sqlite3" ]] ||
            ! CONAN_HOME="${cacheHome}" python3 "${envDir}/runtime.py" cache "${envDir}/cache/Manifest.json" >/dev/null 2>&1; then
            needsRestore=true
        fi
    fi
    if [[ "${needsRestore}" == true ]]; then
        local sourceArchive archiveList backupHome
        mkdir -p "$(dirname "${cacheHome}")" || return 1
        stagingHome="$(mktemp -d "${cacheHome}.staging.XXXXXX")" || return 1
        # 保留已有 binary 和 default profile；锁文件约束 recipe revision，失败不动原目录。
        if [[ -d "${cacheHome}" ]]; then
            cp -a --reflink=auto "${cacheHome}/." "${stagingHome}/" || return 1
        fi
        export CONAN_HOME="${stagingHome}"
        if ! archiveList="$(python3 "${envDir}/runtime.py" archives "${envDir}/cache/Manifest.json")"; then
            export CONAN_HOME="${cacheHome}"
            return 1
        fi
        if [[ -z "${archiveList}" ]]; then
            echo "错误: 受控 manifest 中没有 Conan source cache 归档。" >&2
            export CONAN_HOME="${cacheHome}"
            return 1
        fi
        while IFS= read -r sourceArchive; do
            if ! conan cache restore "${sourceArchive}" >/dev/null; then
                echo "错误: source cache 恢复失败，原 Conan home 保留；暂存目录为 ${stagingHome}。" >&2
                export CONAN_HOME="${cacheHome}"
                return 1
            fi
        done <<< "${archiveList}"
        if [[ ! -f "${stagingHome}/p/cache.sqlite3" ]]; then
            echo "错误: Conan source cache 恢复后缺少 p/cache.sqlite3。" >&2
            export CONAN_HOME="${cacheHome}"
            return 1
        fi
        if ! _DcpOfflinePrepareHome "${rootDir}" "${envDir}" "${cmakeVersion}"; then
            export CONAN_HOME="${cacheHome}"
            return 1
        fi
        if ! python3 "${envDir}/runtime.py" cache "${envDir}/cache/Manifest.json" --restored >/dev/null; then
            export CONAN_HOME="${cacheHome}"
            return 1
        fi
        printf '%s\n' "${cacheDigest}" > "${stagingHome}/.offline-env-cache.sha256" || return 1
        if [[ -e "${cacheHome}" ]]; then
            backupHome="${cacheHome}.backup.${stagingHome##*.}"
            if [[ -e "${backupHome}" ]]; then
                echo "错误: 缓存备份目录已存在: ${backupHome}" >&2
                return 1
            fi
            mv "${cacheHome}" "${backupHome}" || return 1
        fi
        if ! mv -T "${stagingHome}" "${cacheHome}"; then
            [[ -z "${backupHome:-}" ]] || mv "${backupHome}" "${cacheHome}"
            export CONAN_HOME="${cacheHome}"
            return 1
        fi
    else
        export CONAN_HOME="${cacheHome}"
        if [[ "${needsPrepare}" == true ]]; then
            _DcpOfflinePrepareHome "${rootDir}" "${envDir}" "${cmakeVersion}" || return 1
        fi
    fi
    if [[ "${needsRestore}" == true || "${needsPrepare}" == true ]]; then
        printf '%s\n' "${preparationDigest}" > "${preparationMarker}" || return 1
    fi
    if [[ "${exclusiveLease}" == true ]]; then
        flock -s "${DCP_CONAN_LEASE_FD}" || return 1
        # 读租约取得后再检查当前代；不可假定锁降级期间没有恢复者插入。
        [[ -f "${marker}" && "$(cat "${marker}")" == "${cacheDigest}" &&
           -f "${preparationMarker}" && "$(cat "${preparationMarker}")" == "${preparationDigest}" ]] || {
            echo "错误：Conan 缓存代次在租约转换时改变，请重试。" >&2
            return 1
        }
    fi

    export CONAN_HOME="${cacheHome}"
    export DCP_OFFLINE=1
    export DCP_CONAN_HOST_PROFILE="${cacheHome}/profiles/dcp-offline"
    export DCP_CONAN_BUILD_PROFILE="${cacheHome}/profiles/dcp-offline"
    export DCP_CONAN_LOCKFILE="${cacheHome}/dcp-offline.lock"
    if [[ "${quiet}" != 1 ]]; then
        echo "DCP 离线环境已就绪（Conan ${expectedConan}，系统 CMake ${cmakeVersion}）。"
        echo "CONAN_HOME=${CONAN_HOME}"
    fi
}

_DcpOfflinePrepareHome()
{
    local rootDir="$1" envDir="$2" cmakeVersion="$3"
    CC=gcc CXX=g++ conan profile detect --force --name=dcp-offline-detected 2>&1 >/dev/null || return 1
    python3 "${envDir}/runtime.py" profile "${CONAN_HOME}/profiles/dcp-offline-detected" \
        "${CONAN_HOME}/profiles/dcp-offline" "${cmakeVersion}" || return 1
    # 登记版本由现行 recipe 维护，子进程隔离其变量及 shell 选项。
    DCP_RECIPE_REFS_DIR="${CONAN_HOME}/dcp-recipe-refs" \
        python3 "${rootDir}/scripts/build/dependencies.py" prepare >/dev/null || return 1
    # 比较本次 export 的精确结果，避免锁文件静默选择修改前的本地 recipe。
    python3 "${envDir}/runtime.py" exports "${envDir}/cache/Manifest.json" \
        "${CONAN_HOME}/dcp-recipe-refs" || return 1
    python3 "${envDir}/runtime.py" lock "${envDir}/cache/Manifest.json" \
        "${CONAN_HOME}/dcp-offline.lock" || return 1
    conan remote disable '*' >/dev/null || return 1
}

_DcpOfflineBootstrap "$@"
_dcpOfflineStatus=$?
unset -f _DcpOfflineBootstrap _DcpOfflinePrepareHome
if [[ "${_dcpOfflineStatus}" != 0 ]]; then
    return "${_dcpOfflineStatus}" 2>/dev/null || exit "${_dcpOfflineStatus}"
fi
unset _dcpOfflineStatus

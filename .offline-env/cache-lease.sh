# 由 bootstrap source；锁位于 home 外，恢复不能替换活跃消费者的目录。
DcpAcquireCacheLease()
{
    local home="$1" mode="$2"
    if [[ -n "${DCP_CONAN_LEASE_FD:-}" && "${DCP_CONAN_LEASE_HOME:-}" == "${home}" ]] &&
        [[ "${DCP_CONAN_LEASE_FD}" =~ ^[0-9]+$ ]] &&
        { true <&"${DCP_CONAN_LEASE_FD}"; } 2>/dev/null &&
        [[ "$(readlink -f "/proc/self/fd/${DCP_CONAN_LEASE_FD}")" == "${home}.dcp-lease" ]]; then
        [[ "${mode}" != exclusive ]] || {
            echo "错误：当前会话仍持有 Conan 使用租约，不能在其子进程重置缓存。" >&2
            return 1
        }
        return 0
    fi
    mkdir -p "$(dirname "${home}")" || return 1
    exec {DCP_CONAN_LEASE_FD}>"${home}.dcp-lease" || return 1
    export DCP_CONAN_LEASE_FD DCP_CONAN_LEASE_HOME="${home}"
    case "${mode}" in
        shared) flock -s "${DCP_CONAN_LEASE_FD}" || return 1 ;;
        exclusive) flock -x "${DCP_CONAN_LEASE_FD}" || return 1 ;;
        *) echo "错误：缓存租约模式非法" >&2; return 1 ;;
    esac
}

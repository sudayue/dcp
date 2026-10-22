#ifndef DCP_INFRA_PROCESS_PROCESS_IDENTITY_H
#define DCP_INFRA_PROCESS_PROCESS_IDENTITY_H

#include <cstdint>
#include <string_view>

namespace dcp::process {
/** @brief 同一本机 PID 命名空间内的一次进程身份；启动时间为 Linux 开机后的原始时钟 tick。 */
struct ProcessIdentity
{
    int pid;
    std::uint64_t startTicks;
};
/** @brief 解析 Linux /proc/pid/stat 第 22 字段，保留原始 tick 单位；畸形或非正值抛 invalid_argument。 */
std::uint64_t ParseProcessStartTicks(std::string_view stat);
/** @brief 从操作系统采集当前进程身份；读取或解析失败抛异常，不生成替代身份。 */
ProcessIdentity ReadCurrentProcessIdentity();
}  // namespace dcp::process
#endif

/** @brief 向启动观察者交付一次就绪事实；未配置管道时保持普通进程行为。 */
#ifndef DCP_INFRA_PROCESS_STARTUP_READINESS_H
#define DCP_INFRA_PROCESS_STARTUP_READINESS_H

#include "infra/file/UniqueFileDescriptor.h"

namespace dcp::process {
class StartupReadiness final
{
public:
    /** @brief 接管 DCP_READY_FD 指定的可写管道，非法配置抛出异常；描述符在 exec 后关闭。 */
    StartupReadiness();
    bool Enabled() const noexcept;
    /** @brief 写入一次 READY 换行并关闭管道；无观察者或已交付时无操作，写入失败抛出异常。 */
    void Notify();

private:
    file::UniqueFileDescriptor m_descriptor;
};
}  // namespace dcp::process
#endif

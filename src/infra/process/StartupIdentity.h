#ifndef DCP_INFRA_PROCESS_STARTUP_IDENTITY_H
#define DCP_INFRA_PROCESS_STARTUP_IDENTITY_H

#include <optional>
#include <string>

namespace dcp::process {
/** @brief 读取并移除监督进程提供的 DCP_INSTANCE_ID；须在启动线程前调用。
 * 未设置时返回 nullopt；空值或非规范 UUID v4 抛出 invalid_argument。
 * 该身份只用于第一次启动尝试，后续代次由 App 生成新身份。
 */
std::optional<std::string> TakeInitialInstanceId();
}  // namespace dcp::process
#endif

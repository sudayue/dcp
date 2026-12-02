#ifndef DCP_PLUGINS_FRAMEWORK_API_EXECUTOR_OUTCOME_H
#define DCP_PLUGINS_FRAMEWORK_API_EXECUTOR_OUTCOME_H

#include <functional>

#include <dcp/plugin/Plugin.h>

namespace dcp::plugin {
/** @brief 一次候选结果交付；可内联完成，回调和捕获销毁必须在 Runtime 锁外。 */
using ExecutorDone = std::function<void(ExecutorOutcome)>;

/** @brief 仅宿主适配和运行时在外部缓冲与本地载荷之间移交所有权。 */
struct ExecutorBufferAccess
{
    static ExecutorSuccess Adopt(std::string_view bytes, ExecutorSuccess::BufferOwner owner)
    {
        ExecutorSuccess result;
        result.external = {bytes, std::move(owner)};
        return result;
    }
    static auto Take(ExecutorSuccess& result) noexcept { return std::move(result.external); }
};
}  // namespace dcp::plugin

#endif

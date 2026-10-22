#ifndef DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONFIG_H
#define DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTION_CONFIG_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <string_view>
#include <vector>

#include "contracts/PluginRegistration.h"

namespace dcp::memory {
class MemoryBudget;
}
namespace dcp::plugin {
/** @brief 本代有效执行配置；操作合同和实际容量在装配边界一次确定，运行期间只读。 */
struct PluginExecutionConfig
{
    std::shared_ptr<memory::MemoryBudget> memoryBudget;
    /// 启动时冻结的单次工作预留 W；随每次执行使用，不由该次请求配置。
    std::size_t workingMemoryBytes = 0;
    bool workingMemoryIncludesInputAndResult = false;
    std::vector<EnabledOperation> operations;
    std::size_t maxActiveExecutions = 1;
    std::size_t maxLiveSessions = 64;
    std::size_t maxQueuedTasks = 64;
    std::size_t maxQueuedInputBytes = 64 * 1024 * 1024;
    std::size_t maxRetainedInputBytes = 64 * 1024 * 1024;
    std::size_t allowedThreads = 1;
    std::size_t maxCallInputBytes = 64 * 1024 * 1024;
    std::size_t maxCallWindow = 4;
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};

    const EnabledOperation* FindOperation(std::string_view name) const noexcept
    {
        for (const auto& enabled : operations) {
            if (enabled.operation.name == name) {
                return &enabled;
            }
        }
        return nullptr;
    }
};
}  // namespace dcp::plugin
#endif

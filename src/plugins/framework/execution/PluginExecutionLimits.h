/** @file PluginExecutionLimits.h
 * @brief 插件实例固定容量与一次调用的期限和生命周期。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_EXECUTION_LIMITS_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_EXECUTION_LIMITS_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

#include "contracts/ExecutionCall.h"
#include "contracts/PluginRegistration.h"
#include "infra/payload/Payload.h"

namespace dcp::plugin {
class ExecutionExitLease;
class RuntimeAdmissionLease;

/** @brief 实例上限；maxRunning 为正，maxQueued 为 0 表示不排队。 */
struct PluginExecutionLimits
{
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxQueuedSize = 64 * 1024 * 1024;  ///< 排队正文总容量上限，单位字节。
};

/** @brief 已接纳的完整操作与本地输入；机制直接使用单次固定额度，不再按名称回查目录。 */
struct PluginExecutionTask
{
    std::string requestId;
    EnabledOperation operation;
    payload::Payload input;
};

/** @brief 单次执行上下文，期限从接纳前计时，覆盖排队与实际执行。 */
struct PluginExecutionBudget
{
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    std::optional<execution_contract::ExecutionBinding> binding;
    /// 本次任务的取消事实；只采样状态，不结束实际执行的资源寿命。
    std::function<bool()> stopRequested = {};
    /// 真实请求资源之后才析构的退出租约；独立机制消费者正常缺失。
    std::shared_ptr<ExecutionExitLease> executionLease{};
    /// 接收输入前已保留的逻辑任务名额及输入额度，由执行机制接管，不能再次计费。
    std::shared_ptr<RuntimeAdmissionLease> preparedSessionLease{};
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_EXECUTION_LIMITS_H

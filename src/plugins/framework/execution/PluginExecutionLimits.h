/** @file PluginExecutionLimits.h
 * @brief 插件实例容量与一次调用的期限、结果预算。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_EXECUTION_LIMITS_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_EXECUTION_LIMITS_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>

#include "contracts/ExecutionContract.h"

namespace dcp::plugin {
class ExecutionExitLease;
class RuntimeAdmissionLease;

/** @brief 实例上限；maxRunning 为正，maxQueued 为 0 表示不排队。 */
struct PluginExecutionLimits
{
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxQueuedSize = 64 * 1024 * 1024;   ///< 排队正文总容量上限，单位字节。
    std::size_t maxPayloadSize = 16 * 1024 * 1024;  ///< 单次输入正文容量上限，单位字节。
    std::size_t maxResultSize = 64 * 1024 * 1024;   ///< 单次结果容量上限，单位字节。
};

/** @brief 单次调用预算，期限从接纳前计时，覆盖排队与实际执行。 */
struct PluginExecutionBudget
{
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    std::size_t maxResultSize = 64 * 1024 * 1024;  ///< 本次调用结果容量上限，单位字节。
    std::optional<execution_contract::ExecutionBinding> binding;
    /// 本次作用域的取消事实；只采样状态，不结束实际执行的资源寿命。
    std::function<bool()> stopRequested = {};
    /// 真实请求资源之后才析构的退出租约；没有scope的独立消费者正常缺失。
    std::shared_ptr<ExecutionExitLease> executionLease{};
    /// RPC直取输入时先预留拥有字节，Runtime以零输入的会话准入接管，避免重复计费。
    std::shared_ptr<RuntimeAdmissionLease> preparedInputLease{};
    /// 接收输入前已保留的逻辑任务名额及输入额度，由执行机制接管，不能再次计费。
    std::shared_ptr<RuntimeAdmissionLease> preparedSessionLease{};
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_EXECUTION_LIMITS_H

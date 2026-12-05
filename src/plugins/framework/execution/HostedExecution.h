#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_HOSTED_EXECUTION_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_HOSTED_EXECUTION_H

#include <functional>
#include <utility>
#include <variant>

#include "PluginExecutionLimits.h"
#include "infra/payload/Payload.h"
#include "plugins/framework/api/Plugin.h"

namespace dcp::plugin {
class PluginShutdown;
class ChildCallSession;

/** @brief 统一候选结果正文由 Payload 持有，包括 ABI 移交的外部缓冲。 */
struct RuntimeOutcome
{
    RuntimeOutcome(ExecutorOutcome candidate)
        : outcome(std::move(candidate))
    {
        if (auto* success = std::get_if<ExecutorSuccess>(&outcome.value)) {
            resultBody = payload::Payload(std::move(success->result));
        }
    }
    RuntimeOutcome(payload::Payload body, std::string message)
        : outcome(ExecutorOutcome::Succeeded({}, std::move(message)))
        , resultBody(std::move(body))
    {
    }

    std::size_t ResultSize() const { return resultBody.ByteSize(); }
    operator ExecutorOutcome() &&
    {
        if (auto* success = std::get_if<ExecutorSuccess>(&outcome.value)) {
            success->result = resultBody.MemoryBytes();
        }
        return std::move(outcome);
    }

    ExecutorOutcome outcome;
    payload::Payload resultBody;
};

using RuntimeDone = std::function<void(RuntimeOutcome)>;

/** @brief 当前执行独占输入和额度；所有借用在 execute 返回前有效。 */
struct HostedCall
{
    const PluginExecutionTask& request;
    const PluginExecutionBudget& budget;
    ChildCallSession& children;
    const PluginShutdown& shutdown;
    const std::function<bool()>& stopRequested;
    payload::Payload input;
    std::shared_ptr<void> inputAdmission;
    PayloadEncoding outputEncoding;
    std::size_t allowedThreads;
};

class AbiPlugin;

// 仓内旧夹具仍可接入同一调度器。正式宿主只构造具体的 ABI 实例。
using PluginInstance = std::variant<std::shared_ptr<Plugin>, std::shared_ptr<AbiPlugin>>;
}  // namespace dcp::plugin
#endif

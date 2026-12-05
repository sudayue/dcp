#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_HOSTED_EXECUTION_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_HOSTED_EXECUTION_H

#include <functional>
#include <optional>
#include <utility>

#include "infra/payload/Payload.h"
#include "plugins/framework/api/Plugin.h"

namespace dcp::plugin {
class PluginShutdown;

/** @brief 宿主内部候选结果拥有插件交付的外部缓冲，旧 C++ 插件保留字符串结果。 */
struct RuntimeOutcome
{
    RuntimeOutcome(ExecutorOutcome candidate)
        : outcome(std::move(candidate))
    {
    }
    RuntimeOutcome(payload::Payload body, std::string message)
        : outcome(ExecutorOutcome::Succeeded({}, std::move(message)))
        , nativeBody(std::move(body))
    {
    }

    std::size_t ResultSize() const
    {
        return nativeBody ? nativeBody->ByteSize() : std::get<ExecutorSuccess>(outcome.value).result.size();
    }
    operator ExecutorOutcome() &&
    {
        if (nativeBody) {
            std::get<ExecutorSuccess>(outcome.value).result = nativeBody->MemoryBytes();
        }
        return std::move(outcome);
    }

    ExecutorOutcome outcome;
    std::optional<payload::Payload> nativeBody;
};

using RuntimeDone = std::function<void(RuntimeOutcome)>;

struct HostedInput
{
    std::optional<payload::Payload> native;
    PayloadEncoding encoding;
    const PluginShutdown& shutdown;
};

/** @brief ABI 代次的显式执行能力，由宿主装配；所有端口仅借用同一代插件。 */
struct HostedExecution
{
    std::function<payload::PayloadReceiver(const Plugin&, std::size_t)> beginInput;
    std::function<std::optional<storage::FileFailure>(const Plugin&, payload::Payload&)> restoreInput;
    std::function<RuntimeOutcome(Plugin&, const ExecutionRequest&, const PluginExecutionContext&, HostedInput&)>
        execute;
};
}  // namespace dcp::plugin
#endif

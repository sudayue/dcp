#ifndef DCP_PLUGINS_FRAMEWORK_API_PLUGIN_CONTEXT_PORTS_H
#define DCP_PLUGINS_FRAMEWORK_API_PLUGIN_CONTEXT_PORTS_H

#include <cstddef>
#include <functional>
#include <string>
#include <vector>

#include "PluginCaller.h"
#include "PluginExecutionContext.h"
#include "contracts/PluginContract.h"

namespace dcp::plugin {
/** @brief 当前执行拥有的待选择子请求；关联和父任务绑定由 Runtime 派发时建立。 */
struct WorkflowCall
{
    PluginOperationRef target;
    std::string inputData;
};

/** @brief 将已失败的子调用结果转换为保留实际执行事实的摘要。 */
CallFailure SummarizeCallFailure(const execution_contract::ExecutionOutcome& outcome);

/** @brief 执行会话装配作者上下文的内部端口值，不属于安装 SDK。 */
struct PluginContextPorts
{
    struct TaskIdentity
    {
        std::string rootTaskId;
        std::string taskId;
    };
    using CallConsumer = std::function<CallItemSummary(std::size_t, execution_contract::ExecutionOutcome&)>;
    using CallPort = std::function<
        std::vector<execution_contract::ExecutionOutcome>(std::vector<WorkflowCall>, CallOptions, CallConsumer)>;
    using PreparedChild = std::variant<WorkflowCall, CallFailure>;
    using InputPreparer = std::function<PreparedChild(std::size_t)>;
    using LazyCallPort =
        std::function<std::vector<CallItemSummary>(std::size_t, InputPreparer, CallOptions, CallConsumer)>;
    CallPort call;
    std::function<bool()> stopRequested;
    std::function<void(WorkflowProgress)> progress;
    LazyCallPort lazyCall = {};
    TaskIdentity identity = {};

    /** @brief 移交身份并借用当前执行栈持有的端口，直到上下文析构。 */
    PluginExecutionContext Bind() & { return PluginExecutionContext(*this); }

    /** @brief 有界地派发子调用，并保证结果数量与请求数一致。 */
    static std::vector<execution_contract::ExecutionOutcome> CallChildren(
        const PluginContextPorts* ports, std::vector<WorkflowCall> invocations, CallOptions options
    );
};
}  // namespace dcp::plugin
#endif

#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_CONTEXT_PORTS_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_PLUGIN_CONTEXT_PORTS_H

#include <functional>
#include <utility>

#include "plugins/framework/api/PluginExecutionContext.h"

namespace dcp::plugin {
/** @brief 执行会话装配作者上下文的内部端口值，不属于安装 SDK。 */
struct PluginContextPorts
{
    using CallConsumer = PluginExecutionContext::CallConsumer;
    using CallPort = PluginExecutionContext::CallPort;
    using InputPreparer = PluginExecutionContext::InputPreparer;
    using LazyCallPort = PluginExecutionContext::LazyCallPort;
    using TaskIdentity = PluginExecutionContext::TaskIdentity;
    CallPort call;
    std::function<bool()> stopRequested;
    std::function<void(WorkflowProgress)> progress;
    LazyCallPort lazyCall = {};
    TaskIdentity identity = {};

    /** @brief 将会话端口一次移动绑定至执行栈；不分配第二套会话状态。 */
    PluginExecutionContext Bind() &&
    {
        return PluginExecutionContext(
            std::move(call), std::move(stopRequested), std::move(progress), std::move(lazyCall), std::move(identity)
        );
    }
};
}  // namespace dcp::plugin
#endif

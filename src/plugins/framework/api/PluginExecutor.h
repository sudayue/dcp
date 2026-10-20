/**
 * @file PluginExecutor.h
 * @brief 具体插件唯一的同步执行接口。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTOR_H
#define DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTOR_H

#include "ExecutorOutcome.h"
#include "PluginExecutionContext.h"
#include "contracts/ExecutionCall.h"

namespace dcp::plugin {

using ExecutionRequest = execution_contract::ExecutionRequest;

class PluginExecutor
{
public:
    virtual ~PluginExecutor() = default;

    /**
     * @brief 同步执行已由正式入口校对发布选择及实例固定输入预算的业务请求。
     * @param request 调用期间借用的请求标识、操作与原始输入字节。
     * @param context 调用期间借用的期限、停止查询及资源预算。
     * @return 拥有成功业务字节或错误的候选结果；Compute 约束候选输出，统一入口建立编码与回执后交付本地正文。
     * @note 统一 Runtime 负责选择和实例启用关系，Compute 负责接纳输入预算；具体执行器不复验原值。
     *       执行器仍须检查业务正文、实际算法输出和工作内存；不保存参数引用，异常由 Runtime 边界隔离。
     */
    virtual ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext& context) = 0;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_API_PLUGIN_EXECUTOR_H

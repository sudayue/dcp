/**
 * @file PluginExecutor.h
 * @brief 具体插件唯一的同步执行接口。
 */
#ifndef DCP_PLUGIN_PLUGIN_EXECUTOR_H
#define DCP_PLUGIN_PLUGIN_EXECUTOR_H

#include "PluginExecutionContext.h"
#include "common/Execution/ExecutionContract.h"

namespace dcp::plugin {

using ExecutionRequest = execution_contract::ExecutionRequest;

class PluginExecutor
{
public:
    virtual ~PluginExecutor() = default;

    /**
     * @brief 同步执行已通过平台协议校验的业务请求。
     * @param request 调用期间借用的操作、schema 与输入字节。
     * @param context 调用期间借用的期限、停止查询及资源预算。
     * @return 拥有成功载荷或错误的统一结果；业务不支持时返回明确失败。
     * @note 不保存参数引用；异常由 Runtime 边界隔离。注册描述由装配层另行持有。
     */
    virtual execution_contract::ExecutionOutcome Execute(const ExecutionRequest& request,
                                                         const PluginExecutionContext& context) = 0;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGIN_PLUGIN_EXECUTOR_H

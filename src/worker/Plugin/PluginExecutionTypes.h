/**
 * @file PluginExecutionTypes.h
 * @brief PluginManager 执行接口的内部结果类型（proto-free）
 *
 * PluginManager 对外执行接口（Calculate/StartExecution/GetExecution）返回这些内部类型，
 * 不再暴露 dcp::plugin::v1::*Response。Plugin Proto 仅停留在 PluginClient 适配层。
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_EXECUTION_TYPES_H
#define DCP_WORKER_PLUGIN_PLUGIN_EXECUTION_TYPES_H

#include <cstdint>
#include <string>

#include "ExecutionTypes.h"

namespace dcp {

/**
 * @brief Plugin 同步/异步调用在 Worker 侧的业务状态
 */
enum class PluginInvocationStatus
{
    kSucceeded,
    kRouteNotFound,
    kTransportFailure,
    kRejected,
};

/**
 * @brief 同步计算结果（CalculateExecution）
 *
 * 取代旧 PluginInvocationResult + 出参 CalculateExecutionResponse 的组合。
 * pluginStatus 携带 Plugin 返回的协议状态（kRejected/kSucceeded 时为 Plugin 原始状态，
 * kRouteNotFound/kTransportFailure 时为 Worker 侧合成的等效状态）；resultJson 为序列化 JSON 文本。
 */
struct PluginCalculationResult
{
    PluginInvocationStatus status = PluginInvocationStatus::kRejected;
    ResultStatus pluginStatus;
    std::string resultJson;
};

/**
 * @brief 异步执行启动结果（StartExecution）
 *
 * rpcSucceeded=false 表示传输层失败；status 为 Plugin 返回的协议状态。
 */
struct PluginStartResult
{
    bool rpcSucceeded = false;
    std::string rpcErrorMessage;
    ResultStatus status;
};

/**
 * @brief 异步执行查询结果（GetExecution）
 *
 * rpcSucceeded=false 表示传输层失败；其余字段来自 Plugin 返回的 GetExecutionResponse。
 * state/resultJson 对应协议层 ExecutionState/Struct 的内部表示。
 */
struct PluginQueryResult
{
    bool rpcSucceeded = false;
    std::string rpcErrorMessage;
    ResultStatus status;
    std::string jobId;
    TaskExecutionState state = TaskExecutionState::kUnspecified;
    std::uint32_t progressPercent = 0;
    std::string resultJson;
    std::string errorMessage;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_EXECUTION_TYPES_H

/**
 * @file ExecutionTypes.h
 * @brief Worker 执行域共享内部类型（proto-free）
 *
 * Task 与 Plugin 子系统共用的执行状态与状态码枚举，避免 Plugin 子系统依赖 Task 头。
 * 协议层（dcp::v1::*）与内部类型之间的映射只发生在协议适配层（TaskService/PluginClient）。
 */

#ifndef DCP_WORKER_EXECUTION_TYPES_H
#define DCP_WORKER_EXECUTION_TYPES_H

#include <cstdint>
#include <string>

namespace dcp {

/**
 * @brief Worker 内部执行状态
 *
 * 取代协议层 dcp::v1::JobState 与 dcp::plugin::v1::ExecutionState 在内部类型中的使用。
 * 命名加 Task 前缀以区别于 dcp_plugin 库内同名的 dcp::ExecutionState（不同库、不同二进制，不共存）。
 */
enum class TaskExecutionState
{
    kUnspecified,
    kPending,
    kRunning,
    kSucceeded,
    kFailed,
};

/**
 * @brief 内部操作结果码，与 dcp::v1::OperationCode 一一对应
 */
enum class ResultCode
{
    kOk,
    kInvalidArgument,
    kNotFound,
    kAlreadyExists,
    kUnavailable,
    kTimeout,
    kInternalError,
    kNotSupported,
};

/**
 * @brief 内部操作状态（结果码 + 消息）
 */
struct ResultStatus
{
    ResultCode code = ResultCode::kInternalError;
    std::string message;
};

}  // namespace dcp

#endif  // DCP_WORKER_EXECUTION_TYPES_H

#ifndef DCP_COMMON_ERROR_ERROR_CODE_H
#define DCP_COMMON_ERROR_ERROR_CODE_H

namespace dcp {

/**
 * @file ErrorCode.h
 * @brief 统一错误码定义
 * 
 * 错误码分层规则：
 * - 0: 成功
 * - 1xxx: 请求侧错误（客户端参数错误、资源不存在、状态冲突等）
 * - 2xxx: 服务侧错误（内部异常、服务不可用、超时等）
 * 
 * @note 新增错误码时需同步更新 ErrorCodeToString 函数
 */

/**
 * @brief 统一业务错误码枚举
 * 
 * 用于 HTTP/RPC 响应中的错误标识，便于调用方程序化处理。
 */
enum class ErrorCode {
    kOk = 0,               ///< 成功，无错误
    kInvalidArgument = 1001, ///< 请求参数无效（如字段缺失、格式错误）
    kNotFound = 1002,     ///< 资源不存在（如 job_id/task_id/worker_id 找不到）
    kConflict = 1003,     ///< 资源状态冲突（如任务已终态、任务被其他 Worker 租用）
    kInternal = 2001,     ///< 服务内部错误（如数据库异常、未预期的状态）
    kUnavailable = 2002,  ///< 服务不可用（如 Worker 离线、服务正在关闭）
    kTimeout = 2003,      ///< 操作超时（如 RPC 调用超时、租约过期）
};

}  // namespace dcp

#endif  // DCP_COMMON_ERROR_ERROR_CODE_H

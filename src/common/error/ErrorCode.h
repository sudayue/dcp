/**
 * @file ErrorCode.h
 * @brief 统一错误码定义
 *
 * 提供系统全局统一的错误码枚举，用于 HTTP/RPC 响应中的错误标识。
 * 调用方可通过错误码程序化处理不同类型的错误情况。
 *
 * @section error_code_design 错误码分层设计
 *
 * 错误码采用分层设计，便于快速定位问题类型：
 * - 0: 成功，无错误
 * - 1xxx: 请求侧错误（客户端问题）
 *   - 参数格式错误、必填字段缺失
 *   - 资源不存在（job/task/worker 找不到）
 *   - 状态冲突（任务已终态、重复操作）
 * - 2xxx: 服务侧错误（服务端问题）
 *   - 内部异常、数据库错误
 *   - 服务不可用、Worker 离线
 *   - 操作超时
 *
 * @section error_code_usage 使用示例
 *
 * @code
 * // 设置错误响应
 * response->set_code(static_cast<int>(ErrorCode::kNotFound));
 * response->set_message("job not found: " + jobId);
 *
 * // 检查错误码
 * if (response->code() == static_cast<int>(ErrorCode::kOk)) {
 *     // 处理成功响应
 * }
 * @endcode
 *
 * @note 新增错误码时需同步更新 ErrorCodeToHttpStatus 映射函数
 * @see dcp::MasterServiceImpl::ErrorCodeToHttpStatus
 */

#ifndef DCP_COMMON_ERROR_ERROR_CODE_H
#define DCP_COMMON_ERROR_ERROR_CODE_H

namespace dcp {

/**
 * @enum ErrorCode
 * @brief 统一业务错误码枚举
 *
 * 定义系统全局使用的错误码，覆盖常见的业务错误场景。
 * 错误码设计遵循 HTTP 状态码的语义，便于映射到 HTTP 响应状态。
 */
enum class ErrorCode {
    kOk = 0,               ///< 成功，无错误。操作正常完成，响应数据有效。

    // ==================== 1xxx: 请求侧错误 ====================

    kInvalidArgument = 1001, ///< 请求参数无效。
                           ///< 场景：字段缺失、格式错误、值超出范围、JSON 解析失败。
                           ///< HTTP 映射：400 Bad Request

    kNotFound = 1002,     ///< 资源不存在。
                          ///< 场景：job_id/task_id/worker_id 找不到对应记录。
                          ///< HTTP 映射：404 Not Found

    kConflict = 1003,     ///< 资源状态冲突。
                          ///< 场景：任务已处于终态（SUCCESS/FAILED/CANCELED）、
                          ///< 重复提交、并发修改冲突。
                          ///< HTTP 映射：409 Conflict

    // ==================== 2xxx: 服务侧错误 ====================

    kInternal = 2001,     ///< 服务内部错误。
                          ///< 场景：数据库异常、文件 I/O 错误、未预期的状态、
                          ///< 空指针、内存分配失败。
                          ///< HTTP 映射：500 Internal Server Error

    kUnavailable = 2002,  ///< 服务不可用。
                          ///< 场景：Worker 离线、服务正在关闭、资源耗尽、
                          ///< 依赖服务不可用。
                          ///< HTTP 映射：503 Service Unavailable

    kTimeout = 2003,      ///< 操作超时。
                          ///< 场景：RPC 调用超时、任务执行超时、锁等待超时。
                          ///< HTTP 映射：408 Request Timeout
};

}  // namespace dcp

#endif  // DCP_COMMON_ERROR_ERROR_CODE_H

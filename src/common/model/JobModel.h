/**
 * @file JobModel.h
 * @brief 作业/任务/错误码等通用数据模型
 *
 * 定义 TaskStatus、JobStatus、ErrorCode 等枚举及 WorkerSnapshot 等结构体。
 * 用于 Master 与 Worker 之间的数据交换。
 *
 * 状态流转：PENDING->RUNNING->SUCCESS/FAILED；取消：PENDING->CANCELED，RUNNING->CANCELING->CANCELED。
 */

#ifndef DCP_COMMON_MODEL_JOB_MODEL_H
#define DCP_COMMON_MODEL_JOB_MODEL_H

#include <cstdint>
#include <string>

namespace dcp {

/** 任务状态。由 Master 管理，Worker 上报推进。 */
enum class TaskStatus {
    kPending = 0,   ///< 待分发
    kRunning = 1,   ///< 执行中
    kSuccess = 2,   ///< 成功
    kFailed = 3,    ///< 失败
    kCanceling = 4, ///< 取消中
    kCanceled = 5,  ///< 已取消
};

/** 作业状态。由其下任务状态聚合得出。 */
enum class JobStatus {
    kPending = 0,   ///< 待处理
    kRunning = 1,   ///< 运行中
    kSuccess = 2,   ///< 成功
    kFailed = 3,    ///< 失败
    kCanceling = 4, ///< 取消中
    kCanceled = 5,  ///< 已取消
};

/** 统一业务错误码。0=成功；1xxx=请求侧；2xxx=服务侧。 */
enum class ErrorCode {
    kOk = 0,
    kInvalidArgument = 1001,  ///< 参数无效
    kNotFound = 1002,         ///< 资源不存在
    kConflict = 1003,         ///< 状态冲突
    kInternal = 2001,         ///< 内部错误
    kUnavailable = 2002,     ///< 服务不可用
    kTimeout = 2003,         ///< 超时
};

/** 轻量级错误结果，code=0 表示成功。 */
struct SimpleError {
    int32_t code = 0;
    std::string message;
};

/** Worker 快照，用于监控与调试。 */
struct WorkerSnapshot {
    std::string endpoint;
    bool online;
    uint64_t lastHeartbeatMs;
};

std::string TaskStatusToString(TaskStatus status);
std::string JobStatusToString(JobStatus status);

}  // namespace dcp

#endif  // DCP_COMMON_MODEL_JOB_MODEL_H

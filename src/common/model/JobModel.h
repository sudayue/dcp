/**
 * @file JobModel.h
 * @brief 作业/任务通用数据模型头文件
 *
 * 定义任务状态、作业状态、Worker 快照等通用枚举和结构体。
 * 与 protobuf 定义互补，部分结构体用于内部传递（不通过 RPC 暴露）。
 *
 * @see dcp::ManagerStore
 * @see dcp::WorkerStore
 */

#ifndef DCP_COMMON_MODEL_JOB_MODEL_H
#define DCP_COMMON_MODEL_JOB_MODEL_H

#include <cstdint>
#include <string>

namespace dcp {

/**
 * @enum TaskStatus
 * @brief 任务状态枚举
 *
 * 状态流转：
 * PENDING -> RUNNING -> SUCCESS/FAILED
 *         \-> CANCELING -> CANCELED
 */
enum class TaskStatus {
    kPending = 0,   ///< 待处理
    kRunning = 1,   ///< 运行中
    kSuccess = 2,   ///< 成功
    kFailed = 3,    ///< 失败
    kCanceling = 4, ///< 取消中
    kCanceled = 5,  ///< 已取消
};

/**
 * @enum JobStatus
 * @brief 作业状态枚举
 */
enum class JobStatus {
    kPending = 0,   ///< 待处理
    kRunning = 1,   ///< 运行中
    kSuccess = 2,   ///< 成功
    kFailed = 3,    ///< 失败
    kCanceling = 4, ///< 取消中
    kCanceled = 5,  ///< 已取消
};

/**
 * @struct SimpleError
 * @brief 轻量级错误结果（Worker 侧操作使用）
 */
struct SimpleError {
    int32_t code = 0;   ///< 错误码，0 表示成功
    std::string message; ///< 错误消息
};

/**
 * @struct WorkerSnapshot
 * @brief Worker 快照（内部使用，不通过 proto 暴露）
 */
struct WorkerSnapshot {
    std::string endpoint;          ///< Worker 地址
    bool online;                   ///< 是否在线
    uint32_t runningTaskCount;     ///< 运行中任务数
    uint32_t idleSlotCount;        ///< 空闲槽位数
    uint64_t lastHeartbeatMs;      ///< 最后心跳时间
};

/**
 * @brief 将任务状态转为字符串
 * @param status 任务状态
 * @return 状态字符串
 */
std::string TaskStatusToString(TaskStatus status);

/**
 * @brief 将作业状态转为字符串
 * @param status 作业状态
 * @return 状态字符串
 */
std::string JobStatusToString(JobStatus status);

}  // namespace dcp

#endif  // DCP_COMMON_MODEL_JOB_MODEL_H

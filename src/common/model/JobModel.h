/**
 * @file JobModel.h
 * @brief 作业/任务通用数据模型头文件
 *
 * 定义任务状态、作业状态、Worker 快照等通用枚举和结构体。
 * 这些模型用于 Master 和 Worker 之间的数据交换，部分结构体用于内部传递（不通过 RPC 暴露）。
 *
 * @section status_state_machine 状态机设计
 *
 * Task 和 Job 共享相同的状态定义，状态流转规则如下：
 *
 * 正常流程：
 * @verbatim
 * PENDING -> RUNNING -> SUCCESS
 *                   \-> FAILED
 * @endverbatim
 *
 * 取消流程：
 * @verbatim
 * PENDING -> CANCELED（直接取消）
 * RUNNING -> CANCELING -> CANCELED（等待运行中任务完成）
 * @endverbatim
 *
 * 终态：SUCCESS、FAILED、CANCELED（不可再变更）
 *
 * @see dcp::JobRuntime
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
 * 定义任务在生命周期中的各个状态。任务状态由 Master 的 JobRuntime 管理，
 * Worker 通过 RPC 上报任务执行结果来推进状态。
 *
 * @section task_status_flow 状态流转
 *
 * - PENDING：初始状态，任务已创建等待分发
 * - RUNNING：任务已分发到 Worker，正在执行
 * - SUCCESS：任务执行成功，结果可用
 * - FAILED：任务执行失败，message 字段包含错误信息
 * - CANCELING：任务正在取消中，等待 Worker 确认
 * - CANCELED：任务已取消
 */
enum class TaskStatus {
    kPending = 0,   ///< 待处理：任务已创建，等待分发到 Worker
    kRunning = 1,   ///< 运行中：任务已分发，Worker 正在执行
    kSuccess = 2,   ///< 成功：任务执行完成，结果可用
    kFailed = 3,    ///< 失败：任务执行失败，message 包含错误信息
    kCanceling = 4, ///< 取消中：收到取消请求，等待 Worker 确认
    kCanceled = 5,  ///< 已取消：任务已取消，不再执行
};

/**
 * @enum JobStatus
 * @brief 作业状态枚举
 *
 * 定义作业在生命周期中的各个状态。作业状态由其下所有任务的状态聚合计算得出。
 *
 * @section job_status_aggregation 状态聚合规则
 *
 * - PENDING：所有任务都是 PENDING
 * - RUNNING：至少一个任务处于 RUNNING
 * - SUCCESS：所有任务都成功完成
 * - FAILED：至少一个任务失败（且没有取消）
 * - CANCELING：收到取消请求，有任务还在运行
 * - CANCELED：所有任务都已取消
 */
enum class JobStatus {
    kPending = 0,   ///< 待处理：作业已创建，任务等待分发
    kRunning = 1,   ///< 运行中：至少一个任务正在执行
    kSuccess = 2,   ///< 成功：所有任务执行成功
    kFailed = 3,    ///< 失败：至少一个任务失败
    kCanceling = 4, ///< 取消中：正在取消，等待运行中任务完成
    kCanceled = 5,  ///< 已取消：所有任务已取消
};

/**
 * @struct SimpleError
 * @brief 轻量级错误结果
 *
 * 用于 Worker 侧操作的错误返回，避免抛出异常。
 * code 为 0 表示成功，非零表示错误。
 */
struct SimpleError {
    int32_t code = 0;   ///< 错误码，0 表示成功，非零表示错误
    std::string message; ///< 错误消息，描述错误详情
};

/**
 * @struct WorkerSnapshot
 * @brief Worker 快照
 *
 * 用于内部传递 Worker 状态信息，不通过 protobuf 暴露。
 * 主要用于监控、调试和管理界面展示。
 */
struct WorkerSnapshot {
    std::string endpoint;          ///< Worker 地址，格式为 "ip:port"
    bool online;                   ///< 是否在线（心跳未超时）
    uint64_t lastHeartbeatMs;      ///< 最后心跳时间戳（毫秒）
};

/**
 * @brief 将任务状态转为字符串
 *
 * 用于日志输出和 JSON 序列化。
 *
 * @param status 任务状态枚举值
 * @return 对应的状态字符串（大写），未知状态返回 "UNKNOWN"
 */
std::string TaskStatusToString(TaskStatus status);

/**
 * @brief 将作业状态转为字符串
 *
 * 用于日志输出和 JSON 序列化。
 *
 * @param status 作业状态枚举值
 * @return 对应的状态字符串（大写），未知状态返回 "UNKNOWN"
 */
std::string JobStatusToString(JobStatus status);

}  // namespace dcp

#endif  // DCP_COMMON_MODEL_JOB_MODEL_H

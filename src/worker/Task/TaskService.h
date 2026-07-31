/**
 * @file TaskService.h
 * @brief Master 到 Worker 的异步任务 RPC 适配层
 */

#ifndef DCP_WORKER_TASK_TASK_SERVICE_H
#define DCP_WORKER_TASK_TASK_SERVICE_H

#include <atomic>
#include <string>

#include "worker_execution.pb.h"

namespace dcp {

class TaskExecutor;

class TaskService final : public dcp::v1::WorkerExecutionService
{
public:
    /**
     * @brief 构造执行服务，借用 TaskExecutor 并保存当前 Worker instance_id
     * @param taskExecutor 可空的非拥有组件指针；为空时所有请求返回内部错误
     * @param workerInstanceId 当前 Worker 进程实例 ID
     */
    TaskService(TaskExecutor* taskExecutor, std::string workerInstanceId);

    void StartTask(google::protobuf::RpcController* controller, const dcp::v1::StartTaskRequest* request,
                   dcp::v1::StartTaskResponse* response, google::protobuf::Closure* done) override;
    void GetTask(google::protobuf::RpcController* controller, const dcp::v1::GetTaskRequest* request,
                 dcp::v1::GetTaskResponse* response, google::protobuf::Closure* done) override;
    void CalculateTask(google::protobuf::RpcController* controller, const dcp::v1::CalculateTaskRequest* request,
                       dcp::v1::CalculateTaskResponse* response, google::protobuf::Closure* done) override;

    /** @brief 切换 Ready 状态：未 Ready 时所有 Task RPC 返回 UNAVAILABLE，不建绑定不占容量 */
    void SetReady(bool ready);

private:
    bool IsReady() const { return m_ready.load(std::memory_order_acquire); }
    /**
     * @brief 校验请求绑定的 Worker 实例
     * @param expectedWorkerInstanceId Master 选择目标时记录的 Worker 实例 ID
     * @param status 校验失败时写入的结构化状态
     * @param failureReason 校验失败时写入的 Worker 失败原因
     * @return 实例 ID 非空且与当前 Worker 精确匹配时返回 true
     */
    bool ValidateWorkerInstance(const std::string& expectedWorkerInstanceId, dcp::v1::OperationStatus& status,
                                dcp::v1::WorkerFailureReason* failureReason) const;

    TaskExecutor* m_taskExecutor = nullptr;  ///< 借用 WorkerApp 持有的 TaskExecutor，不参与所有权
    std::string m_workerInstanceId;          ///< 当前 Worker 进程 instance_id
    std::atomic<bool> m_ready{false};        ///< Ready Gate：全部子模块就绪并注册后才置 true
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_TASK_SERVICE_H

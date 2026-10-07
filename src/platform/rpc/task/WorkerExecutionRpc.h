/** @file WorkerExecutionRpc.h
 * @brief v3 Worker 探测与拥有业务字节的异步执行边界。
 */
#ifndef DCP_PLATFORM_RPC_TASK__WORKER_EXECUTION_RPC_H
#define DCP_PLATFORM_RPC_TASK__WORKER_EXECUTION_RPC_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>

#include "worker_execution_v3.pb.h"

namespace dcp {
class TaskService;
class WorkerExecutionRpc final : public worker::v3::WorkerExecutionService
{
public:
    /** @brief 借用 TaskService；调用方先关闭接纳并排空服务，再销毁适配器及业务服务。 */
    WorkerExecutionRpc(TaskService& tasks, std::string workerInstanceId, std::size_t maxInputBytes = 16 * 1024 * 1024);
    void WorkerProbe(
        google::protobuf::RpcController* controller, const worker::v3::WorkerProbeRequest* request,
        worker::v3::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override;
    void Execute(
        google::protobuf::RpcController* controller, const execution::v3::ExecuteRequest* request,
        execution::v3::ExecuteResponse* response, google::protobuf::Closure* done
    ) override;
    void SetReady(bool ready) noexcept;

private:
    TaskService& m_tasks;
    std::string m_workerInstanceId;
    std::uint32_t m_capacity;
    std::size_t m_maxInputBytes;
    std::atomic<bool> m_ready{false};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_RPC_TASK__WORKER_EXECUTION_RPC_H

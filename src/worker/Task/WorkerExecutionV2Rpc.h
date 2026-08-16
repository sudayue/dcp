/**
 * @file WorkerExecutionV2Rpc.h
 * @brief Master 到 Worker 的 v2 同步执行 RPC Adapter
 */

#ifndef DCP_WORKER_TASK_WORKER_EXECUTION_V2_RPC_H
#define DCP_WORKER_TASK_WORKER_EXECUTION_V2_RPC_H

#include <atomic>
#include <cstdint>
#include <string>

#include "worker_execution_v2.pb.h"

namespace dcp {

class TaskService;

/** @brief 将 v2 Probe/Calculate 协议映射到既有 TaskService 同步业务链 */
class WorkerExecutionV2Rpc final : public dcp::worker::v2::WorkerExecutionV2Service
{
public:
    WorkerExecutionV2Rpc(TaskService* taskService, std::string workerInstanceId);

    void WorkerProbe(google::protobuf::RpcController* controller, const dcp::worker::v2::WorkerProbeRequest* request,
                     dcp::worker::v2::WorkerProbeResponse* response, google::protobuf::Closure* done) override;

    void Calculate(google::protobuf::RpcController* controller, const dcp::worker::v2::WorkerCalculateRequest* request,
                   dcp::worker::v2::WorkerCalculateResponse* response, google::protobuf::Closure* done) override;

    /** @brief 全部 Worker 子模块就绪后开放同步计算 */
    void SetReady(bool ready);

private:
    TaskService* m_taskService = nullptr;
    std::string m_workerInstanceId;
    std::uint32_t m_capacity = 0;
    std::atomic<bool> m_ready{false};
};

}  // namespace dcp

#endif  // DCP_WORKER_TASK_WORKER_EXECUTION_V2_RPC_H

/**
 * @file WorkerExecutionServiceImpl.h
 * @brief Master 到 Worker 的异步任务 RPC 适配层
 */

#ifndef DCP_WORKER_SERVICE_WORKER_EXECUTION_SERVICE_IMPL_H
#define DCP_WORKER_SERVICE_WORKER_EXECUTION_SERVICE_IMPL_H

#include "worker_execution.pb.h"

namespace dcp {

class WorkerComponent;

class WorkerExecutionServiceImpl final : public dcp::v1::WorkerExecutionService
{
public:
    explicit WorkerExecutionServiceImpl(WorkerComponent* workerComponent);

    void StartTask(google::protobuf::RpcController* controller, const dcp::v1::StartTaskRequest* request,
                   dcp::v1::StartTaskResponse* response, google::protobuf::Closure* done) override;
    void GetTask(google::protobuf::RpcController* controller, const dcp::v1::GetTaskRequest* request,
                 dcp::v1::GetTaskResponse* response, google::protobuf::Closure* done) override;
    void CalculateTask(google::protobuf::RpcController* controller, const dcp::v1::CalculateTaskRequest* request,
                       dcp::v1::CalculateTaskResponse* response, google::protobuf::Closure* done) override;

private:
    WorkerComponent* m_workerComponent = nullptr;  ///< 借用 WorkerApp 持有的 WorkerComponent，不参与所有权
};

}  // namespace dcp

#endif  // DCP_WORKER_SERVICE_WORKER_EXECUTION_SERVICE_IMPL_H

/**
 * @file WorkerServiceImpl.h
 * @brief Worker 端 RPC 服务实现头文件
 */

#ifndef DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H
#define DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

#include <string>

#include <brpc/server.h>

#include "adapter/BellhopAdapter.h"
#include "scheduler.pb.h"

namespace dcp {

class WorkerRuntime;  // 前向声明

class WorkerServiceImpl : public dcp::v1::WorkerService {
public:
    explicit WorkerServiceImpl(BellhopAdapter* bellhopAdapter, WorkerRuntime* runtime = nullptr);
    ~WorkerServiceImpl() override;

    void ExecuteTask(google::protobuf::RpcController* controller,
                     const dcp::v1::ExecuteTaskRequest* request,
                     dcp::v1::ExecuteTaskResponse* response,
                     google::protobuf::Closure* done) override;

private:
    BellhopAdapter* m_bellhopAdapter;
    WorkerRuntime* m_runtime;
};

}  // namespace dcp

#endif  // DCP_WORKER_SERVICE_WORKER_SERVICE_IMPL_H

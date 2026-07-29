/**
 * @file MasterHttpGateway.h
 * @brief Master 北向 HTTP/RPC 网关
 *
 * route_key 直接从 URL 路径（HTTP）或 JobRequest.route_key（RPC）解析；旧同步计算入口的顶层 id
 * 仅在本网关转换为 plugin_id 并解析 route_key。同步计算转发至 WorkerRouter，异步任务转发至 JobManager；
 * 目录查询由 WorkerDirectory 提供。
 */

#ifndef DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H
#define DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H

#include "MasterHttp.pb.h"

namespace dcp {

class JobManager;
class WorkerDirectory;
class WorkerRouter;

/** @brief brpc 北向 RESTful 路由映射 */
inline constexpr const char* kMasterRestfulMapping =
    "/api/dcp/v1/plugins/*/calculate => Calculate, "
    "/api/dcp/v1/plugins/*/jobs => SubmitJob, "
    "/api/dcp/v1/jobs/calculate => Calculate, "
    "/api/dcp/v1/jobs/status => QueryJob, "
    "/api/dcp/v1/jobs/* => QueryJob, "
    "/api/dcp/v1/algorithms => ListAlgorithms, "
    "/api/dcp/v1/models => ListModels";

/** @brief 将北向协议调用转发到作业管理模块 */
class MasterHttpGateway final : public dcp::v1::MasterHttpService
{
public:
    MasterHttpGateway(WorkerRouter* workerRouter, JobManager* jobManager, WorkerDirectory* workerDirectory);

    void SubmitJob(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                   dcp::v1::JobResponse* response, google::protobuf::Closure* done) override;
    void Calculate(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                   dcp::v1::JobResponse* response, google::protobuf::Closure* done) override;
    void QueryJob(google::protobuf::RpcController* controller, const dcp::v1::QueryJobRequest* request,
                  dcp::v1::QueryJobResponse* response, google::protobuf::Closure* done) override;
    void ListAlgorithms(google::protobuf::RpcController* controller, const dcp::v1::ListAlgorithmsRequest* request,
                        dcp::v1::ListAlgorithmsResponse* response, google::protobuf::Closure* done) override;
    void ListModels(google::protobuf::RpcController* controller, const dcp::v1::ListModelsRequest* request,
                    dcp::v1::ListModelsResponse* response, google::protobuf::Closure* done) override;

private:
    WorkerRouter* m_workerRouter = nullptr;        ///< 借用，不参与所有权
    JobManager* m_jobManager = nullptr;            ///< 借用，不参与所有权
    WorkerDirectory* m_workerDirectory = nullptr;  ///< 借用，不参与所有权
};

}  // namespace dcp

#endif  // DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H

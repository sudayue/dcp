/**
 * @file MasterHttpGateway.h
 * @brief Master 北向 HTTP/RPC 网关
 *
 * route_key 直接从 URL 路径（HTTP）或 JobRequest.route_key（RPC）解析，
 * 转发至 RouteJobCoordinator；ListModels/ListAlgorithms 由 WorkerDirectory 提供。
 */

#ifndef DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H
#define DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H

#include "MasterHttp.pb.h"

namespace dcp {

class RouteJobCoordinator;
class WorkerDirectory;

/** @brief brpc 北向 RESTful 路由映射 */
inline constexpr const char* kMasterRestfulMapping =
    "/api/dcp/v1/plugins/*/calculate => Calculate, "
    "/api/dcp/v1/plugins/*/jobs => SubmitJob, "
    "/api/dcp/v1/jobs/status => QueryJob, "
    "/api/dcp/v1/jobs/* => QueryJob, "
    "/api/dcp/v1/algorithms => ListAlgorithms, "
    "/api/dcp/v1/models => ListModels";

/** @brief 将北向协议调用转发到作业管理模块 */
class MasterHttpGateway final : public dcp::v1::MasterHttpService
{
public:
    MasterHttpGateway(RouteJobCoordinator* routeJobCoordinator, WorkerDirectory* workerDirectory);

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
    RouteJobCoordinator* m_routeJobCoordinator = nullptr;  ///< 借用，不参与所有权
    WorkerDirectory* m_workerDirectory = nullptr;          ///< 借用，不参与所有权
};

}  // namespace dcp

#endif  // DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H

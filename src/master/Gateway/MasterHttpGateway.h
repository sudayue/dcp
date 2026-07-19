/**
 * @file MasterHttpGateway.h
 * @brief Master 北向 HTTP/RPC 网关
 *
 * 新 route_key 路径在本网关内直接解析；旧 plugin_id/id envelope 兼容路径经
 * LegacyHttpAdapter -> LegacyRouteResolver 解析，便于外部切流后整体删除（2.2）。
 */

#ifndef DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H
#define DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H

#include "LegacyHttpAdapter.h"
#include "MasterHttp.pb.h"

namespace dcp {

class RouteJobCoordinator;
class LegacyRouteResolver;

/** @brief brpc 北向 RESTful 路由映射 */
inline constexpr const char* kMasterRestfulMapping =
    "/api/dcp/v1/plugins/*/jobs/calculate => Calculate, "
    "/api/dcp/v1/plugins/*/jobs/submit => SubmitJob, "
    "/api/dcp/v1/plugins/*/calculate => Calculate, "
    "/api/dcp/v1/plugins/*/jobs => SubmitJob, "
    "/api/dcp/v1/jobs/calculate => Calculate, "
    "/api/dcp/v1/jobs/submit => SubmitJob, "
    "/api/dcp/v1/jobs/status => QueryJob, "
    "/api/dcp/v1/jobs/* => QueryJob, "
    "/api/dcp/v1/algorithms => ListAlgorithms, "
    "/api/dcp/v1/models => ListModels";

/** @brief 将北向协议调用转发到作业管理模块 */
class MasterHttpGateway final : public dcp::v1::MasterHttpService
{
public:
    MasterHttpGateway(RouteJobCoordinator* routeJobCoordinator, LegacyRouteResolver* legacyResolver);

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
    LegacyRouteResolver* m_legacyResolver = nullptr;       ///< 借用，不参与所有权
    LegacyHttpAdapter m_legacyAdapter;
};

}  // namespace dcp

#endif  // DCP_MASTER_GATEWAY_MASTER_HTTP_GATEWAY_H

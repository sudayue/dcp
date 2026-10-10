
#include "NodeControlRpc.h"

#include <exception>
#include <utility>

#include <brpc/closure_guard.h>

#include "NodeService.h"
#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp {
namespace {
constexpr int kMaxReportedProfiles = 4096;

bool ValidateSession(
    std::uint32_t protocolVersion, const std::string& endpoint, const std::string& instanceId, std::string& error
)
{
    if (protocolVersion != protocol::v6::kExecutionProtocolVersion || !IsValidUuid(instanceId)) {
        error = "Worker 控制协议版本或实例身份无效";
        return false;
    }
    try {
        net::RequireFixed("Worker endpoint", endpoint);
        return true;
    } catch (const std::exception& exception) {
        error = exception.what();
        return false;
    }
}
}  // namespace

NodeControlRpc::NodeControlRpc(NodeService& workerService, NodeProbeFunction probeWorker, std::string controlInstanceId)
    : m_nodeService(workerService)
    , m_registration(workerService, std::move(probeWorker))
    , m_controlInstanceId(controlInstanceId.empty() ? GenerateUuidV4() : std::move(controlInstanceId))
{
}

void NodeControlRpc::RegisterWorker(
    const node::v6::RegisterWorkerRequest& request, node::v6::RegisterWorkerResponse* response
)
{
    response->set_protocol_version(protocol::v6::kExecutionProtocolVersion);
    response->set_success(false);
    response->set_control_instance_id(m_controlInstanceId);
    std::string error;
    if (!ValidateSession(request.protocol_version(), request.endpoint(), request.instance_id(), error) ||
        request.capacity() == 0) {
        response->set_message(error.empty() ? "Worker 计算容量必须大于零" : error);
        return;
    }
    try {
        const auto result = m_registration.Register({request.endpoint(), request.instance_id(), request.capacity()});
        response->set_success(result.accepted);
        response->set_message(result.message);
    } catch (const std::exception& exception) {
        response->set_message("Worker 登记异常：" + std::string(exception.what()));
    } catch (...) {
        response->set_message("Worker 登记发生未知异常");
    }
}

void NodeControlRpc::WorkerHeartbeat(
    const node::v6::WorkerHeartbeatRequest& request, node::v6::WorkerHeartbeatResponse* response
)
{
    response->set_protocol_version(protocol::v6::kExecutionProtocolVersion);
    response->set_registered(false);
    std::string error;
    if (!ValidateSession(request.protocol_version(), request.endpoint(), request.instance_id(), error)) {
        return;
    }
    response->set_registered(m_nodeService.TouchNode({request.endpoint(), request.instance_id()}));
}

void NodeControlRpc::ReportPlugins(
    const node::v6::ReportPluginsRequest& request, node::v6::ReportPluginsResponse* response
)
{
    response->set_protocol_version(protocol::v6::kExecutionProtocolVersion);
    response->set_success(false);
    std::string error;
    if (!ValidateSession(request.protocol_version(), request.endpoint(), request.instance_id(), error) ||
        request.plugins_size() > kMaxReportedProfiles || request.report_sequence() == 0) {
        response->set_message(error.empty() ? "插件容量报告超过 4096 条或源序号为零" : error);
        return;
    }
    try {
        NodePluginReport report;
        report.session = {request.endpoint(), request.instance_id()};
        report.reportSequence = request.report_sequence();
        report.instances.reserve(static_cast<std::size_t>(request.plugins_size()));
        for (const auto& source : request.plugins()) {
            auto instance = protocol::v6::ReadInstanceAdvertisement(source, error);
            if (!instance) {
                response->set_message(error);
                return;
            }
            auto& publication = instance->advertisement.definition;
            report.instances.push_back(
                {std::move(instance->instanceId),
                 std::move(instance->rpcEndpoint),
                 std::move(instance->instanceName),
                 {{std::move(publication.release), std::move(publication.metadata), std::move(publication.operations),
                   publication.limits},
                  std::move(instance->advertisement.enabledOperations),
                  instance->advertisement.maxLiveSessions}}
            );
        }
        const auto result = m_nodeService.ApplyReleaseReport(report);
        response->set_success(result.accepted);
        response->set_message(result.message);
    } catch (const std::exception& exception) {
        response->set_message("插件报告异常：" + std::string(exception.what()));
    } catch (...) {
        response->set_message("插件报告发生未知异常");
    }
}

void NodeControlRpc::RegisterWorker(
    google::protobuf::RpcController*, const node::v6::RegisterWorkerRequest* request,
    node::v6::RegisterWorkerResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void NodeControlRpc::WorkerHeartbeat(
    google::protobuf::RpcController*, const node::v6::WorkerHeartbeatRequest* request,
    node::v6::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    WorkerHeartbeat(*request, response);
}

void NodeControlRpc::ReportPlugins(
    google::protobuf::RpcController*, const node::v6::ReportPluginsRequest* request,
    node::v6::ReportPluginsResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    ReportPlugins(*request, response);
}
}  // namespace dcp

#include "MasterControlRpc.h"

#include <exception>
#include <utility>

#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "Net/Endpoint.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "runtime/node/WorkerService.h"

namespace dcp {
namespace {
constexpr int kMaxReportedProfiles = 4096;

bool ValidateSession(
    std::uint32_t protocolVersion, const std::string& endpoint, const std::string& instanceId, std::string& error
)
{
    if (protocolVersion != protocol::v4::kExecutionProtocolVersion || !IsValidUuid(instanceId)) {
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

MasterControlRpc::MasterControlRpc(
    WorkerService& workerService, WorkerProbeFunction probeWorker, std::string controlInstanceId
)
    : m_workerService(workerService)
    , m_registration(workerService, std::move(probeWorker))
    , m_controlInstanceId(controlInstanceId.empty() ? GenerateUuidV4() : std::move(controlInstanceId))
{
}

void MasterControlRpc::RegisterWorker(
    const node::v4::RegisterWorkerRequest& request, node::v4::RegisterWorkerResponse* response
)
{
    response->set_protocol_version(protocol::v4::kExecutionProtocolVersion);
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

void MasterControlRpc::WorkerHeartbeat(
    const node::v4::WorkerHeartbeatRequest& request, node::v4::WorkerHeartbeatResponse* response
)
{
    response->set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    response->set_registered(false);
    std::string error;
    if (!ValidateSession(request.protocol_version(), request.endpoint(), request.instance_id(), error)) {
        return;
    }
    response->set_registered(m_workerService.TouchWorker({request.endpoint(), request.instance_id()}));
}

void MasterControlRpc::ReportPlugins(
    const node::v4::ReportPluginsRequest& request, node::v4::ReportPluginsResponse* response
)
{
    response->set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    response->set_success(false);
    std::string error;
    if (!ValidateSession(request.protocol_version(), request.endpoint(), request.instance_id(), error) ||
        request.plugins_size() > kMaxReportedProfiles || request.report_sequence() == 0) {
        response->set_message(error.empty() ? "插件容量报告超过 4096 条或源序号为零" : error);
        return;
    }
    try {
        WorkerPluginReport report;
        report.session = {request.endpoint(), request.instance_id()};
        report.reportSequence = request.report_sequence();
        report.instances.reserve(static_cast<std::size_t>(request.plugins_size()));
        for (const auto& source : request.plugins()) {
            auto instance = protocol::v4::ReadInstanceAdvertisement(source, error);
            if (!instance) {
                response->set_message(error);
                return;
            }
            report.instances.push_back(std::move(*instance));
        }
        const auto result = m_workerService.ApplyReleaseReport(report);
        response->set_success(result.accepted);
        response->set_message(result.message);
    } catch (const std::exception& exception) {
        response->set_message("插件报告异常：" + std::string(exception.what()));
    } catch (...) {
        response->set_message("插件报告发生未知异常");
    }
}

void MasterControlRpc::RegisterWorker(
    google::protobuf::RpcController*, const node::v4::RegisterWorkerRequest* request,
    node::v4::RegisterWorkerResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void MasterControlRpc::WorkerHeartbeat(
    google::protobuf::RpcController*, const node::v4::WorkerHeartbeatRequest* request,
    node::v4::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    WorkerHeartbeat(*request, response);
}

void MasterControlRpc::ReportPlugins(
    google::protobuf::RpcController*, const node::v4::ReportPluginsRequest* request,
    node::v4::ReportPluginsResponse* response, google::protobuf::Closure* done
)
{
    brpc::ClosureGuard doneGuard(done);
    ReportPlugins(*request, response);
}
}  // namespace dcp

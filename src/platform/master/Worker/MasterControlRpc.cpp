#include "MasterControlRpc.h"

#include <exception>
#include <utility>

#include <brpc/closure_guard.h>

#include "Identity/Uuid.h"
#include "Net/Endpoint.h"
#include "WorkerService.h"
#include "common/Protocol/ExecutionV3Codec.h"

namespace dcp {
namespace {
constexpr int kMaxReportedProfiles = 4096;

bool ValidateSession(std::uint32_t protocolVersion, const std::string& endpoint, const std::string& instanceId,
                     std::string& error)
{
    if (protocolVersion != protocol::kExecutionProtocolVersion || !IsValidUuid(instanceId)) {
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

MasterControlRpc::MasterControlRpc(WorkerService& workerService, WorkerProbeFunction probeWorker)
    : m_workerService(workerService)
    , m_registration(workerService, std::move(probeWorker))
{
}

void MasterControlRpc::RegisterWorker(const master::v3::RegisterWorkerRequest& request,
                                      master::v3::RegisterWorkerResponse* response)
{
    response->set_protocol_version(protocol::kExecutionProtocolVersion);
    response->set_success(false);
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

void MasterControlRpc::WorkerHeartbeat(const master::v3::WorkerHeartbeatRequest& request,
                                       master::v3::WorkerHeartbeatResponse* response)
{
    response->set_protocol_version(protocol::kExecutionProtocolVersion);
    response->set_registered(false);
    std::string error;
    if (!ValidateSession(request.protocol_version(), request.endpoint(), request.instance_id(), error)) {
        return;
    }
    response->set_registered(m_workerService.TouchWorker({request.endpoint(), request.instance_id()}));
}

void MasterControlRpc::ReportPlugins(const master::v3::ReportPluginsRequest& request,
                                     master::v3::ReportPluginsResponse* response)
{
    response->set_protocol_version(protocol::kExecutionProtocolVersion);
    response->set_success(false);
    std::string error;
    if (!ValidateSession(request.protocol_version(), request.endpoint(), request.instance_id(), error) ||
        request.plugins_size() > kMaxReportedProfiles) {
        response->set_message(error.empty() ? "插件容量报告超过 4096 条" : error);
        return;
    }
    try {
        WorkerPluginReport report;
        report.session = {request.endpoint(), request.instance_id()};
        report.descriptors.reserve(static_cast<std::size_t>(request.plugins_size()));
        for (const auto& source : request.plugins()) {
            auto descriptor = protocol::ReadDescriptor(source, error);
            if (!descriptor) {
                response->set_message(error);
                return;
            }
            report.descriptors.push_back(std::move(*descriptor));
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

void MasterControlRpc::RegisterWorker(google::protobuf::RpcController*,
                                      const master::v3::RegisterWorkerRequest* request,
                                      master::v3::RegisterWorkerResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void MasterControlRpc::WorkerHeartbeat(google::protobuf::RpcController*,
                                       const master::v3::WorkerHeartbeatRequest* request,
                                       master::v3::WorkerHeartbeatResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    WorkerHeartbeat(*request, response);
}

void MasterControlRpc::ReportPlugins(google::protobuf::RpcController*, const master::v3::ReportPluginsRequest* request,
                                     master::v3::ReportPluginsResponse* response, google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);
    ReportPlugins(*request, response);
}
}  // namespace dcp

/**
 * @file MasterControlV2Rpc.cpp
 * @brief Master v2 Worker 控制面 RPC Adapter 实现
 */

#include "MasterControlV2Rpc.h"

#include <exception>
#include <mutex>
#include <utility>

#include <brpc/closure_guard.h>

#include "Net/Endpoint.h"
#include "Plugin/PluginIdentity.h"
#include "Worker/WorkerService.h"

namespace dcp {
namespace {

bool ConvertPlugin(const dcp::common::v2::Plugin& source, PluginInfo* destination)
{
    if (destination == nullptr || source.name().empty()) {
        return false;
    }

    PluginType type = PluginType::kModel;
    if (source.type() == dcp::common::v2::Plugin::MODEL) {
        type = PluginType::kModel;
    } else if (source.type() == dcp::common::v2::Plugin::HOST) {
        type = PluginType::kHost;
    } else {
        return false;
    }

    destination->key = {type, source.subtype(), source.id()};
    destination->name = source.name();
    return IsValidPluginKey(destination->key);
}

}  // namespace

MasterControlV2Rpc::MasterControlV2Rpc(WorkerService& workerService, WorkerProbeFunction probeWorker)
    : m_workerService(workerService), m_probeWorker(std::move(probeWorker))
{
}

void MasterControlV2Rpc::RegisterWorker(const dcp::master::v2::RegisterWorkerRequest& request,
                                        dcp::master::v2::RegisterWorkerResponse* response)
{
    if (request.endpoint().empty() || request.instance_id().empty() || request.capacity() == 0 || !m_probeWorker) {
        response->set_success(false);
        response->set_message("Worker 注册参数无效");
        return;
    }
    try {
        net::RequireFixed("Worker endpoint", request.endpoint());
    } catch (const std::exception& error) {
        response->set_success(false);
        response->set_message(error.what());
        return;
    }

    // 整个 Probe→确认→提交过程全局串行，防止延迟旧注册反向覆盖新实例。
    std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
    WorkerProbeResult probeResult;
    try {
        probeResult = m_probeWorker(request.endpoint());
    } catch (const std::exception& error) {
        response->set_success(false);
        response->set_message("Worker Probe 异常：" + std::string(error.what()));
        return;
    } catch (...) {
        response->set_success(false);
        response->set_message("Worker Probe 发生未知异常");
        return;
    }
    if (!probeResult.succeeded) {
        response->set_success(false);
        response->set_message(probeResult.message.empty() ? "Worker Probe 失败" : probeResult.message);
        return;
    }
    if (probeResult.instanceId != request.instance_id() || probeResult.capacity != request.capacity()) {
        response->set_success(false);
        response->set_message("Worker Probe 身份或 capacity 不匹配");
        return;
    }

    const WorkerRegisterResult result =
        m_workerService.RegisterWorkerV2(request.endpoint(), request.instance_id(), request.capacity());
    response->set_success(result.accepted);
    response->set_message(result.accepted ? "ok" : "Worker 会话登记失败");
}

void MasterControlV2Rpc::WorkerHeartbeat(const dcp::master::v2::WorkerHeartbeatRequest& request,
                                         dcp::master::v2::WorkerHeartbeatResponse* response)
{
    response->set_registered(m_workerService.TouchWorker({request.endpoint(), request.instance_id()}));
}

void MasterControlV2Rpc::ReportPlugins(const dcp::master::v2::ReportPluginsRequest& request,
                                       dcp::master::v2::ReportPluginsResponse* response)
{
    WorkerPluginReport report;
    report.session = {request.endpoint(), request.instance_id()};
    report.plugins.reserve(static_cast<std::size_t>(request.plugins_size()));
    for (const auto& source : request.plugins()) {
        PluginInfo plugin;
        if (!ConvertPlugin(source, &plugin)) {
            response->set_success(false);
            response->set_message("Plugin 报告包含无效逻辑身份或名称");
            return;
        }
        report.plugins.push_back(std::move(plugin));
    }

    const WorkerPluginReportResult result = m_workerService.ApplyPluginReport(report);
    response->set_success(result.accepted);
    response->set_message(result.message);
}

void MasterControlV2Rpc::RegisterWorker(google::protobuf::RpcController* controller,
                                        const dcp::master::v2::RegisterWorkerRequest* request,
                                        dcp::master::v2::RegisterWorkerResponse* response,
                                        google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    RegisterWorker(*request, response);
}

void MasterControlV2Rpc::WorkerHeartbeat(google::protobuf::RpcController* controller,
                                         const dcp::master::v2::WorkerHeartbeatRequest* request,
                                         dcp::master::v2::WorkerHeartbeatResponse* response,
                                         google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    WorkerHeartbeat(*request, response);
}

void MasterControlV2Rpc::ReportPlugins(google::protobuf::RpcController* controller,
                                       const dcp::master::v2::ReportPluginsRequest* request,
                                       dcp::master::v2::ReportPluginsResponse* response,
                                       google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);
    ReportPlugins(*request, response);
}

}  // namespace dcp

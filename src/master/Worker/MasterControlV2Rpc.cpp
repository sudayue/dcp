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

    RegistrationTicket ticket = 0;
    {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        ticket = ++m_registrationSeq;
        m_latestTicket[request.endpoint()] = ticket;
    }
    const auto discardTicket = [this, &request, ticket]() {
        std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
        const auto ticketIterator = m_latestTicket.find(request.endpoint());
        if (ticketIterator != m_latestTicket.end() && ticketIterator->second == ticket) {
            m_latestTicket.erase(ticketIterator);
        }
    };

    // Probe 必须在锁外执行，避免一个慢 Worker 阻塞其他 endpoint 的注册。
    WorkerProbeResult probeResult;
    try {
        probeResult = m_probeWorker(request.endpoint());
    } catch (const std::exception& error) {
        response->set_success(false);
        response->set_message("Worker Probe 异常：" + std::string(error.what()));
        discardTicket();
        return;
    } catch (...) {
        response->set_success(false);
        response->set_message("Worker Probe 发生未知异常");
        discardTicket();
        return;
    }
    if (!probeResult.succeeded) {
        response->set_success(false);
        response->set_message(probeResult.message.empty() ? "Worker Probe 失败" : probeResult.message);
        discardTicket();
        return;
    }
    if (probeResult.instanceId != request.instance_id() || probeResult.capacity != request.capacity()) {
        response->set_success(false);
        response->set_message("Worker Probe 身份或 capacity 不匹配");
        discardTicket();
        return;
    }

    std::lock_guard<bthread::Mutex> registrationLock(m_registrationMutex);
    const auto ticketIterator = m_latestTicket.find(request.endpoint());
    if (ticketIterator == m_latestTicket.end() || ticketIterator->second != ticket) {
        response->set_success(false);
        response->set_message("Worker 注册已被更新实例取代");
        return;
    }

    const WorkerRegisterResult result =
        m_workerService.RegisterWorkerV2(request.endpoint(), request.instance_id(), request.capacity());
    m_latestTicket.erase(ticketIterator);
    response->set_success(result.accepted);
    response->set_message(result.accepted ? "ok" : "Worker 实例登记失败");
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

/**
 * @file MasterSession.cpp
 * @brief Worker 到 Master 的控制面会话实现（C09.1-04 v2-only）
 */

#include "MasterSession.h"

#include <algorithm>
#include <cerrno>
#include <exception>
#include <map>
#include <utility>

#include <brpc/controller.h>
#include <brpc/server.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Plugin/PluginService.h"

namespace dcp {
namespace {

constexpr char kBrpcProtocol[] = "baidu_std";
constexpr int kConnectTimeoutMs = 1000;
constexpr int kBackoffMultiplier = 8;

}  // namespace

MasterSession::MasterSession(MasterSessionOptions options)
    : m_options(std::move(options)),
      m_sessionId(m_options.workerSessionId.empty() ? GenerateUuidV4() : m_options.workerSessionId)
{
    m_options.maxConcurrency = std::max(1, m_options.maxConcurrency);
    m_options.heartbeatInterval = std::max(std::chrono::milliseconds(1), m_options.heartbeatInterval);
    m_options.rpcTimeoutMs = std::max(1, m_options.rpcTimeoutMs);
}

MasterSession::~MasterSession()
{
    Stop();
}

bool MasterSession::Start(PluginService& plugins)
{
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_phase != SessionPhase::kCreated) {
            return false;
        }
    }
    m_plugins = &plugins;
    if (!InitChannel()) {
        ERRLOG("MasterSession 无法连接 Master：%s", m_options.masterAddress.c_str());
        return false;
    }
    if (!RecoverRegistration()) {
        ERRLOG("Worker 注册失败：endpoint=%s instance=%s", m_options.workerEndpoint.c_str(), m_sessionId.c_str());
        return false;
    }

    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_phase = SessionPhase::kRunning;
        m_reportDirty = true;
    }
    if (bthread_start_background(&m_reportThread, nullptr, &MasterSession::ReportRoutine, this) != 0) {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_phase = SessionPhase::kCreated;
        ERRLOG("MasterSession 上报线程启动失败");
        return false;
    }
    INFOLOG("Worker 已注册：endpoint=%s instance=%s", m_options.workerEndpoint.c_str(), m_sessionId.c_str());
    return true;
}

void MasterSession::Stop()
{
    bthread_t reportThread = 0;
    {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        if (m_phase == SessionPhase::kCreated) {
            m_phase = SessionPhase::kStopped;
            return;
        }
        if (m_phase == SessionPhase::kStopped) {
            return;
        }
        if (m_phase == SessionPhase::kStopping) {
            m_condition.wait(lock, [this]() { return m_phase == SessionPhase::kStopped; });
            return;
        }
        m_phase = SessionPhase::kStopping;
        reportThread = m_reportThread;
        m_condition.notify_all();
    }
    if (reportThread != 0) {
        bthread_join(reportThread, nullptr);
    }
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_reportThread = 0;
        m_phase = SessionPhase::kStopped;
        m_condition.notify_all();
    }
}

const std::string& MasterSession::SessionId() const noexcept
{
    return m_sessionId;
}

void MasterSession::NotifyPluginsChanged()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_phase != SessionPhase::kRunning) {
        return;
    }
    m_reportDirty = true;
    ++m_reportGeneration;
    m_condition.notify_one();
}

bool MasterSession::InitChannel()
{
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.timeout_ms = m_options.rpcTimeoutMs;
    options.connect_timeout_ms = kConnectTimeoutMs;
    options.max_retry = 0;
    if (m_channel.Init(m_options.masterAddress.c_str(), &options) != 0) {
        return false;
    }
    m_v2Stub = std::make_unique<dcp::master::v2::MasterControlService_Stub>(&m_channel);
    return true;
}

void MasterSession::CallRegisterWorker(const dcp::master::v2::RegisterWorkerRequest& request,
                                       dcp::master::v2::RegisterWorkerResponse* response)
{
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_v2Stub->RegisterWorker(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->set_success(false);
        response->set_message("Worker 注册 RPC 失败：" + controller.ErrorText());
    }
}

void MasterSession::CallHeartbeat(const dcp::master::v2::WorkerHeartbeatRequest& request,
                                  dcp::master::v2::WorkerHeartbeatResponse* response)
{
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_v2Stub->WorkerHeartbeat(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->set_registered(false);
    }
}

void MasterSession::CallReportPlugins(const dcp::master::v2::ReportPluginsRequest& request,
                                      dcp::master::v2::ReportPluginsResponse* response)
{
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_v2Stub->ReportPlugins(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->set_success(false);
        response->set_message("Plugin 集合上报 RPC 失败：" + controller.ErrorText());
    }
}

void* MasterSession::ReportRoutine(void* argument)
{
    static_cast<MasterSession*>(argument)->RunReportLoop();
    return nullptr;
}

void MasterSession::RunReportLoop()
{
    const auto maxBackoff = m_options.heartbeatInterval * kBackoffMultiplier;
    std::chrono::milliseconds waitDuration{0};
    while (true) {
        if (waitDuration > std::chrono::milliseconds(0) && WaitInterruptibly(waitDuration)) {
            return;
        }
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            if (m_phase != SessionPhase::kRunning) {
                return;
            }
        }

        dcp::master::v2::WorkerHeartbeatRequest heartbeatRequest;
        heartbeatRequest.set_endpoint(m_options.workerEndpoint);
        heartbeatRequest.set_session_id(m_sessionId);
        dcp::master::v2::WorkerHeartbeatResponse heartbeatResponse;
        CallHeartbeat(heartbeatRequest, &heartbeatResponse);
        if (!heartbeatResponse.registered() && !RecoverRegistration()) {
            waitDuration =
                std::min(waitDuration.count() > 0 ? waitDuration * 2 : m_options.heartbeatInterval, maxBackoff);
            continue;
        }

        if (!ReportPluginsIfDirty()) {
            waitDuration =
                std::min(waitDuration.count() > 0 ? waitDuration * 2 : m_options.heartbeatInterval, maxBackoff);
            continue;
        }
        waitDuration = m_options.heartbeatInterval;
    }
}

bool MasterSession::WaitInterruptibly(std::chrono::milliseconds duration)
{
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    if (m_phase == SessionPhase::kRunning && !m_reportDirty) {
        m_condition.wait_for(lock, duration.count() * 1000);
    }
    return m_phase != SessionPhase::kRunning;
}

bool MasterSession::RecoverRegistration()
{
    dcp::master::v2::RegisterWorkerRequest request;
    request.set_endpoint(m_options.workerEndpoint);
    request.set_session_id(m_sessionId);
    request.set_capacity(static_cast<std::uint32_t>(m_options.maxConcurrency));
    dcp::master::v2::RegisterWorkerResponse response;
    CallRegisterWorker(request, &response);
    if (!response.success()) {
        WARNLOG("Worker 控制面会话恢复失败：%s", response.message().c_str());
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_reportDirty = true;
    ++m_reportGeneration;
    m_lastPluginFingerprint.clear();
    return true;
}

dcp::master::v2::ReportPluginsRequest MasterSession::CapturePluginReport() const
{
    const worker::PluginProjection projection = m_plugins->CaptureProjection();
    std::map<PluginKey, std::string> namesByKey;
    for (const auto& instance : projection.plugins) {
        const PluginInfo& identity = instance.identity;
        if (IsValidPluginKey(identity.key) && !identity.name.empty()) {
            namesByKey.emplace(identity.key, identity.name);
        }
    }

    dcp::master::v2::ReportPluginsRequest request;
    request.set_endpoint(m_options.workerEndpoint);
    request.set_session_id(m_sessionId);
    for (const auto& [key, name] : namesByKey) {
        auto* plugin = request.add_plugins();
        plugin->set_id(key.id);
        plugin->set_type(key.type == PluginType::kHost ? dcp::common::v2::Plugin::HOST
                                                       : dcp::common::v2::Plugin::MODEL);
        plugin->set_subtype(key.subtype);
        plugin->set_name(name);
    }
    return request;
}

bool MasterSession::ReportPluginsIfDirty()
{
    std::uint64_t generation = 0;
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (!m_reportDirty) {
            return true;
        }
        generation = m_reportGeneration;
    }
    const auto request = CapturePluginReport();
    const std::string fingerprint = request.SerializeAsString();
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (fingerprint == m_lastPluginFingerprint) {
            if (generation == m_reportGeneration) {
                m_reportDirty = false;
            }
            return true;
        }
    }
    dcp::master::v2::ReportPluginsResponse response;
    CallReportPlugins(request, &response);
    if (!response.success()) {
        WARNLOG("Plugin 集合上报失败：%s", response.message().c_str());
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_lastPluginFingerprint = fingerprint;
    if (generation == m_reportGeneration) {
        m_reportDirty = false;
    }
    return true;
}

void MasterSession::PublishPermanentFailure(const std::string& message)
{
    if (m_options.permanentFailureCallback) {
        try {
            m_options.permanentFailureCallback(message);
        } catch (const std::exception& error) {
            ERRLOG("Worker 永久失败回调抛出异常：%s", error.what());
        } catch (...) {
            ERRLOG("Worker 永久失败回调抛出未知异常");
        }
        return;
    }
    ERRLOG("Worker 控制面被永久拒绝：endpoint=%s message=%s", m_options.workerEndpoint.c_str(), message.c_str());
    brpc::AskToQuit();
}

}  // namespace dcp

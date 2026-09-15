/**
 * @file MasterSession.cpp
 * @brief Worker 到 Master 的控制面会话实现（C09.1-04 v2-only）
 */

#include "MasterSession.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <map>
#include <utility>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>

#include <brpc/controller.h>
#include <brpc/channel.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Plugin/PluginService.h"
#include "master_control_v2.pb.h"
#include "MasterSessionOptions.h"

namespace dcp {
struct MasterSession::Impl
{
    Impl(MasterSessionOptions options);
    ~Impl();
    bool Start(PluginService& plugins);
    void Stop();
    const std::string& InstanceId() const noexcept;
    void NotifyPluginsChanged();

    enum class SessionPhase
    {
        kCreated,
        kRunning,
        kStopping,
        kStopped,
    };

    bool InitChannel();
    void CallRegisterWorker(const dcp::master::v2::RegisterWorkerRequest& request,
                            dcp::master::v2::RegisterWorkerResponse* response);
    void CallHeartbeat(const dcp::master::v2::WorkerHeartbeatRequest& request,
                       dcp::master::v2::WorkerHeartbeatResponse* response);
    void CallReportPlugins(const dcp::master::v2::ReportPluginsRequest& request,
                           dcp::master::v2::ReportPluginsResponse* response);

    static void* ReportRoutine(void* argument);
    void RunReportLoop();
    bool WaitForChangeOrHeartbeat(std::chrono::steady_clock::time_point deadline);
    bool WaitForBackoff(std::chrono::milliseconds duration);
    bool RecoverRegistration();
    bool ReportPluginsIfDirty();
    dcp::master::v2::ReportPluginsRequest CapturePluginReport() const;

    MasterSessionOptions m_options;
    std::string m_instanceId;
    brpc::Channel m_channel;
    std::unique_ptr<dcp::master::v2::MasterControlService_Stub> m_v2Stub;
    PluginService* m_plugins = nullptr;

    mutable bthread::Mutex m_mutex;
    std::atomic<bool> m_startGuard{false};
    bthread::ConditionVariable m_condition;
    SessionPhase m_phase = SessionPhase::kCreated;
    bthread_t m_reportThread{};
    bool m_reportDirty = true;
    std::uint64_t m_reportGeneration = 1;
    std::string m_lastPluginFingerprint;
};

namespace {

constexpr char kBrpcProtocol[] = "baidu_std";
constexpr int kConnectTimeoutMs = 1000;
constexpr int kBackoffMultiplier = 8;

}  // namespace

MasterSession::Impl::Impl(MasterSessionOptions options)
    : m_options(std::move(options)),
      m_instanceId(m_options.workerInstanceId.empty() ? GenerateUuidV4() : m_options.workerInstanceId)
{
    m_options.maxConcurrency = std::max(1, m_options.maxConcurrency);
    m_options.heartbeatInterval = std::max(std::chrono::milliseconds(1), m_options.heartbeatInterval);
    m_options.rpcTimeoutMs = std::max(1, m_options.rpcTimeoutMs);
}

MasterSession::Impl::~Impl()
{
    Stop();
}

bool MasterSession::Impl::Start(PluginService& plugins)
{
    // 原子守卫封堵"锁内检查与解锁后初始化非原子"的并发双 Start 窗口；
    // 守卫在成功后保持占用（会话不支持 Stop 后重启，同原语义）
    if (m_startGuard.exchange(true)) {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        return m_phase == SessionPhase::kRunning;
    }
    const auto abandonStart = [this]() {
        m_startGuard.store(false, std::memory_order_release);
        return false;
    };
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        if (m_phase != SessionPhase::kCreated) {
            m_startGuard.store(false, std::memory_order_release);
            return m_phase == SessionPhase::kRunning;
        }
    }
    m_plugins = &plugins;
    if (!InitChannel()) {
        ERRLOG("MasterSession 无法连接 Master：%s", m_options.masterAddress.c_str());
        return abandonStart();
    }
    if (!RecoverRegistration()) {
        ERRLOG("Worker 注册失败：endpoint=%s instance=%s", m_options.workerEndpoint.c_str(), m_instanceId.c_str());
        return abandonStart();
    }

    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_phase = SessionPhase::kRunning;
        m_reportDirty = true;
    }
    if (bthread_start_background(&m_reportThread, nullptr, &MasterSession::Impl::ReportRoutine, this) != 0) {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        m_phase = SessionPhase::kCreated;
        ERRLOG("MasterSession 上报线程启动失败");
        return false;
    }
    INFOLOG("Worker 已注册：endpoint=%s instance=%s", m_options.workerEndpoint.c_str(), m_instanceId.c_str());
    return true;
}

void MasterSession::Impl::Stop()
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

const std::string& MasterSession::Impl::InstanceId() const noexcept
{
    return m_instanceId;
}

void MasterSession::Impl::NotifyPluginsChanged()
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (m_phase != SessionPhase::kRunning) {
        return;
    }
    m_reportDirty = true;
    ++m_reportGeneration;
    m_condition.notify_one();
}

bool MasterSession::Impl::InitChannel()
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

void MasterSession::Impl::CallRegisterWorker(const dcp::master::v2::RegisterWorkerRequest& request,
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

void MasterSession::Impl::CallHeartbeat(const dcp::master::v2::WorkerHeartbeatRequest& request,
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

void MasterSession::Impl::CallReportPlugins(const dcp::master::v2::ReportPluginsRequest& request,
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

void* MasterSession::Impl::ReportRoutine(void* argument)
{
    static_cast<MasterSession::Impl*>(argument)->RunReportLoop();
    return nullptr;
}

void MasterSession::Impl::RunReportLoop()
{
    const auto maxBackoff = m_options.heartbeatInterval * kBackoffMultiplier;
    auto backoff = m_options.heartbeatInterval;
    auto heartbeatDeadline = std::chrono::steady_clock::now();
    while (true) {
        {
            std::lock_guard<bthread::Mutex> lock(m_mutex);
            if (m_phase != SessionPhase::kRunning) {
                return;
            }
        }
        bool succeeded = true;
        if (std::chrono::steady_clock::now() >= heartbeatDeadline) {
            dcp::master::v2::WorkerHeartbeatRequest heartbeatRequest;
            heartbeatRequest.set_endpoint(m_options.workerEndpoint);
            heartbeatRequest.set_instance_id(m_instanceId);
            dcp::master::v2::WorkerHeartbeatResponse heartbeatResponse;
            CallHeartbeat(heartbeatRequest, &heartbeatResponse);
            succeeded = heartbeatResponse.registered() || RecoverRegistration();
            if (succeeded) {
                heartbeatDeadline = std::chrono::steady_clock::now() + m_options.heartbeatInterval;
            }
        }
        if (succeeded && ReportPluginsIfDirty()) {
            backoff = m_options.heartbeatInterval;
            if (WaitForChangeOrHeartbeat(heartbeatDeadline)) {
                return;
            }
        } else {
            if (WaitForBackoff(backoff)) {
                return;
            }
            backoff = std::min(backoff * 2, maxBackoff);
        }
    }
}

bool MasterSession::Impl::WaitForChangeOrHeartbeat(std::chrono::steady_clock::time_point deadline)
{
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    while (m_phase == SessionPhase::kRunning && !m_reportDirty) {
        const auto remainingUs =
            std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remainingUs <= 0) {
            break;
        }
        m_condition.wait_for(lock, remainingUs);
    }
    return m_phase != SessionPhase::kRunning;
}

bool MasterSession::Impl::WaitForBackoff(std::chrono::milliseconds duration)
{
    std::unique_lock<bthread::Mutex> lock(m_mutex);
    // 失败退避不被 dirty 通知打断：m_reportDirty 只有上报成功才清除，若因 dirty 跳过等待，
    // Master 短暂不可用时会以 RPC 往返频率形成重试风暴；退避期间仅响应 Stop 停机唤醒。
    // bthread ConditionVariable 无带谓词的 wait_for，手动循环到截止时间
    const auto deadline = std::chrono::steady_clock::now() + duration;
    while (m_phase == SessionPhase::kRunning) {
        const auto remainingUs =
            std::chrono::duration_cast<std::chrono::microseconds>(deadline - std::chrono::steady_clock::now()).count();
        if (remainingUs <= 0) {
            break;
        }
        m_condition.wait_for(lock, remainingUs);
    }
    return m_phase != SessionPhase::kRunning;
}

bool MasterSession::Impl::RecoverRegistration()
{
    dcp::master::v2::RegisterWorkerRequest request;
    request.set_endpoint(m_options.workerEndpoint);
    request.set_instance_id(m_instanceId);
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

dcp::master::v2::ReportPluginsRequest MasterSession::Impl::CapturePluginReport() const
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
    request.set_instance_id(m_instanceId);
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

bool MasterSession::Impl::ReportPluginsIfDirty()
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

MasterSession::MasterSession(MasterSessionOptions options) : m_impl(std::make_unique<Impl>(std::move(options))) {}
MasterSession::~MasterSession() = default;
bool MasterSession::Start(PluginService& plugins)
{
    return m_impl->Start(plugins);
}

void MasterSession::Stop()
{
    m_impl->Stop();
}

const std::string& MasterSession::InstanceId() const noexcept
{
    return m_impl->InstanceId();
}

void MasterSession::NotifyPluginsChanged()
{
    m_impl->NotifyPluginsChanged();
}
}  // namespace dcp

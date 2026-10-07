/**
 * @file MasterSession.cpp
 * @brief Worker 到 Master 的控制面会话实现
 */

#include "MasterSession.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <exception>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "MasterSessionOptions.h"
#include "Net/Endpoint.h"
#include "common/Protocol/ExecutionV4Codec.h"
#include "node_control_v4.pb.h"
#include "runtime/execution/PluginService.h"

namespace dcp {
void ValidateMasterSessionPolicy(const MasterSessionPolicy& policy)
{
    if (policy.heartbeatInterval.count() <= 0) {
        throw std::invalid_argument("worker.master_session.heartbeat_interval_ms 必须大于零");
    }
    if (policy.rpcTimeoutMs <= 0) {
        throw std::invalid_argument("worker.control_plane.rpc_timeout_ms 必须大于零");
    }
}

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
        kStarting,
        kRunning,
        kStopping,
        kStopped,
        kFailed,
    };

    bool InitChannel();
    void CallRegisterWorker(
        const dcp::node::v4::RegisterWorkerRequest& request, dcp::node::v4::RegisterWorkerResponse* response
    );
    void CallHeartbeat(
        const dcp::node::v4::WorkerHeartbeatRequest& request, dcp::node::v4::WorkerHeartbeatResponse* response
    );
    void CallReportPlugins(
        const dcp::node::v4::ReportPluginsRequest& request, dcp::node::v4::ReportPluginsResponse* response
    );

    static void* ReportRoutine(void* argument);
    void RunReportLoop();
    bool WaitForChangeOrHeartbeat(std::chrono::steady_clock::time_point deadline);
    bool WaitForBackoff(std::chrono::milliseconds duration);
    bool RecoverRegistration();
    bool ReportPluginsIfDirty();
    dcp::node::v4::ReportPluginsRequest CapturePluginReport() const;

    MasterSessionOptions m_options;
    std::string m_instanceId;
    brpc::Channel m_channel;
    std::unique_ptr<dcp::node::v4::NodeControlService_Stub> m_stub;
    PluginService* m_plugins = nullptr;

    mutable bthread::Mutex m_mutex;
    bool m_stopRequested = false;
    bthread::ConditionVariable m_condition;
    SessionPhase m_phase = SessionPhase::kCreated;
    bthread_t m_reportThread{};
    bool m_reportDirty = true;
    std::uint64_t m_reportGeneration = 1;
    std::uint64_t m_reportSequence = 0;
    std::string m_lastPluginFingerprint;
    std::string m_controlInstanceId;
};

namespace {

constexpr char kBrpcProtocol[] = "baidu_std";
constexpr int kConnectTimeoutMs = 1000;
constexpr int kBackoffMultiplier = 8;

}  // namespace

MasterSession::Impl::Impl(MasterSessionOptions options)
    : m_options(std::move(options))
    , m_instanceId(m_options.workerInstanceId.empty() ? GenerateUuidV4() : m_options.workerInstanceId)
{
    if (m_options.maxConcurrency <= 0) {
        throw std::invalid_argument("MasterSession.maxConcurrency 必须大于零");
    }
    ValidateMasterSessionPolicy(m_options.policy);
}

MasterSession::Impl::~Impl()
{
    Stop();
}

bool MasterSession::Impl::Start(PluginService& plugins)
{
    {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        while (m_phase == SessionPhase::kStarting) {
            m_condition.wait(lock);
        }
        if (m_phase != SessionPhase::kCreated) {
            return m_phase == SessionPhase::kRunning;
        }
        m_phase = SessionPhase::kStarting;
        m_stopRequested = false;
        m_plugins = &plugins;
    }
    bool registered = false;
    try {
        registered = InitChannel() && RecoverRegistration();
    } catch (const std::exception& error) {
        ERRLOG("Worker 控制会话启动异常：%s", error.what());
    } catch (...) {
        ERRLOG("Worker 控制会话启动发生未知异常");
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (registered && !m_stopRequested) {
        m_phase = SessionPhase::kRunning;
        m_reportDirty = true;
        if (bthread_start_background(&m_reportThread, nullptr, &MasterSession::Impl::ReportRoutine, this) == 0) {
            m_condition.notify_all();
            INFOLOG("Worker 已注册：endpoint=%s instance=%s", m_options.workerEndpoint.c_str(), m_instanceId.c_str());
            return true;
        }
        ERRLOG("Worker 控制会话报告线程启动失败");
    }
    m_plugins = nullptr;
    m_stub.reset();
    m_phase = m_stopRequested ? SessionPhase::kStopped : SessionPhase::kCreated;
    m_condition.notify_all();
    return false;
}

void MasterSession::Impl::Stop()
{
    bthread_t reportThread = 0;
    {
        std::unique_lock<bthread::Mutex> lock(m_mutex);
        if (m_phase == SessionPhase::kStarting) {
            m_stopRequested = true;
            m_condition.wait(lock, [this] { return m_phase != SessionPhase::kStarting; });
        }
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
        m_plugins = nullptr;
        m_stub.reset();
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
    if (m_phase != SessionPhase::kRunning && m_phase != SessionPhase::kStarting) {
        return;
    }
    m_reportDirty = true;
    ++m_reportGeneration;
    m_condition.notify_one();
}

bool MasterSession::Impl::InitChannel()
{
    net::RequireFixed("Master 控制 endpoint", m_options.masterAddress);
    net::RequireFixed("Worker endpoint", m_options.workerEndpoint);
    if (!IsValidUuid(m_instanceId)) {
        ERRLOG("Worker 控制会话实例必须是规范 UUID v4");
        return false;
    }
    brpc::ChannelOptions options;
    options.protocol = kBrpcProtocol;
    options.timeout_ms = m_options.policy.rpcTimeoutMs;
    options.connect_timeout_ms = kConnectTimeoutMs;
    options.max_retry = 0;
    if (m_channel.Init(m_options.masterAddress.c_str(), &options) != 0) {
        return false;
    }
    m_stub = std::make_unique<dcp::node::v4::NodeControlService_Stub>(&m_channel);
    return true;
}

void MasterSession::Impl::CallRegisterWorker(
    const dcp::node::v4::RegisterWorkerRequest& request, dcp::node::v4::RegisterWorkerResponse* response
)
{
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.policy.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_stub->RegisterWorker(&controller, &request, response, nullptr);
    if (controller.Failed() || response->protocol_version() != protocol::v4::kExecutionProtocolVersion) {
        response->set_success(false);
        response->set_message("Worker 注册 RPC 失败：" + controller.ErrorText());
    }
}

void MasterSession::Impl::CallHeartbeat(
    const dcp::node::v4::WorkerHeartbeatRequest& request, dcp::node::v4::WorkerHeartbeatResponse* response
)
{
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.policy.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_stub->WorkerHeartbeat(&controller, &request, response, nullptr);
    if (controller.Failed() || response->protocol_version() != protocol::v4::kExecutionProtocolVersion) {
        response->set_registered(false);
    }
}

void MasterSession::Impl::CallReportPlugins(
    const dcp::node::v4::ReportPluginsRequest& request, dcp::node::v4::ReportPluginsResponse* response
)
{
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.policy.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_stub->ReportPlugins(&controller, &request, response, nullptr);
    if (controller.Failed() || response->protocol_version() != protocol::v4::kExecutionProtocolVersion) {
        response->set_success(false);
        response->set_message("Plugin 集合上报 RPC 失败：" + controller.ErrorText());
    }
}

void* MasterSession::Impl::ReportRoutine(void* argument)
{
    auto& session = *static_cast<MasterSession::Impl*>(argument);
    try {
        session.RunReportLoop();
    } catch (const std::exception& error) {
        ERRLOG("Worker 控制报告线程异常：%s", error.what());
        std::lock_guard<bthread::Mutex> lock(session.m_mutex);
        if (session.m_phase == SessionPhase::kRunning) {
            session.m_phase = SessionPhase::kFailed;
        }
        session.m_condition.notify_all();
    } catch (...) {
        ERRLOG("Worker 控制报告线程发生未知异常");
        std::lock_guard<bthread::Mutex> lock(session.m_mutex);
        if (session.m_phase == SessionPhase::kRunning) {
            session.m_phase = SessionPhase::kFailed;
        }
        session.m_condition.notify_all();
    }
    return nullptr;
}

void MasterSession::Impl::RunReportLoop()
{
    const auto maxBackoff = m_options.policy.heartbeatInterval * kBackoffMultiplier;
    auto backoff = m_options.policy.heartbeatInterval;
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
            dcp::node::v4::WorkerHeartbeatRequest heartbeatRequest;
            heartbeatRequest.set_protocol_version(protocol::v4::kExecutionProtocolVersion);
            heartbeatRequest.set_endpoint(m_options.workerEndpoint);
            heartbeatRequest.set_instance_id(m_instanceId);
            dcp::node::v4::WorkerHeartbeatResponse heartbeatResponse;
            CallHeartbeat(heartbeatRequest, &heartbeatResponse);
            succeeded = heartbeatResponse.registered() || RecoverRegistration();
            if (succeeded) {
                heartbeatDeadline = std::chrono::steady_clock::now() + m_options.policy.heartbeatInterval;
            }
        }
        if (succeeded && ReportPluginsIfDirty()) {
            backoff = m_options.policy.heartbeatInterval;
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
    dcp::node::v4::RegisterWorkerRequest request;
    request.set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    request.set_endpoint(m_options.workerEndpoint);
    request.set_instance_id(m_instanceId);
    request.set_capacity(static_cast<std::uint32_t>(m_options.maxConcurrency));
    dcp::node::v4::RegisterWorkerResponse response;
    CallRegisterWorker(request, &response);
    if (!response.success() || !IsValidUuid(response.control_instance_id())) {
        WARNLOG("Worker 控制面会话恢复失败：%s", response.message().c_str());
        return false;
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_controlInstanceId = response.control_instance_id();
    m_reportDirty = true;
    ++m_reportGeneration;
    m_lastPluginFingerprint.clear();
    return true;
}

dcp::node::v4::ReportPluginsRequest MasterSession::Impl::CapturePluginReport() const
{
    const worker::PluginProjection projection = m_plugins->CaptureProjection();
    dcp::node::v4::ReportPluginsRequest request;
    request.set_protocol_version(protocol::v4::kExecutionProtocolVersion);
    request.set_endpoint(m_options.workerEndpoint);
    request.set_instance_id(m_instanceId);
    for (const auto& instance : projection.plugins) {
        protocol::v4::WriteInstanceAdvertisement(
            {instance.instanceId, instance.rpcEndpoint, instance.instanceName,
             MakePluginAdvertisement(instance.descriptor, instance.policy)},
            request.add_plugins()
        );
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
    auto request = CapturePluginReport();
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
    {
        std::lock_guard<bthread::Mutex> lock(m_mutex);
        request.set_report_sequence(++m_reportSequence);
    }
    dcp::node::v4::ReportPluginsResponse response;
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

MasterSession::MasterSession(MasterSessionOptions options)
    : m_impl(std::make_unique<Impl>(std::move(options)))
{
}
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

std::string MasterSession::ControlInstanceId() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->m_mutex);
    if (m_impl->m_phase != Impl::SessionPhase::kRunning && m_impl->m_phase != Impl::SessionPhase::kStarting) {
        return {};
    }
    return m_impl->m_controlInstanceId;
}
}  // namespace dcp

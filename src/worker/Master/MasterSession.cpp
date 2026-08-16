/**
 * @file MasterSession.cpp
 * @brief Worker 到 Master 的控制面会话实现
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
      m_instanceId(m_options.workerInstanceId.empty() ? GenerateUuidV4() : m_options.workerInstanceId)
{
    m_options.maxConcurrency = std::max(1, m_options.maxConcurrency);
    m_options.snapshotInterval = std::max(std::chrono::milliseconds(1), m_options.snapshotInterval);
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
        ERRLOG("Worker 注册失败：endpoint=%s instance=%s", m_options.workerEndpoint.c_str(), m_instanceId.c_str());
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
    INFOLOG("Worker 已注册：endpoint=%s instance=%s", m_options.workerEndpoint.c_str(), m_instanceId.c_str());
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

const std::string& MasterSession::InstanceId() const noexcept
{
    return m_instanceId;
}

std::string MasterSession::MasterEpoch() const
{
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    return m_masterEpoch;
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
    m_legacyStub = std::make_unique<dcp::v1::MasterWorkerControlService_Stub>(&m_channel);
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

void MasterSession::CallLegacySnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                       dcp::v1::ReportWorkerSnapshotResponse* response)
{
    brpc::Controller controller;
    controller.set_timeout_ms(m_options.rpcTimeoutMs);
    controller.set_max_retry(0);
    m_legacyStub->ReportWorkerSnapshot(&controller, &request, response, nullptr);
    if (controller.Failed()) {
        response->mutable_status()->set_code(dcp::v1::OPERATION_CODE_UNAVAILABLE);
        response->mutable_status()->set_message("兼容快照上报 RPC 失败：" + controller.ErrorText());
    }
}

void* MasterSession::ReportRoutine(void* argument)
{
    static_cast<MasterSession*>(argument)->RunReportLoop();
    return nullptr;
}

void MasterSession::RunReportLoop()
{
    const auto maxBackoff = m_options.snapshotInterval * kBackoffMultiplier;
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
        heartbeatRequest.set_instance_id(m_instanceId);
        dcp::master::v2::WorkerHeartbeatResponse heartbeatResponse;
        CallHeartbeat(heartbeatRequest, &heartbeatResponse);
        if (!heartbeatResponse.registered() && !RecoverRegistration()) {
            waitDuration =
                std::min(waitDuration.count() > 0 ? waitDuration * 2 : m_options.snapshotInterval, maxBackoff);
            continue;
        }
        if (!ReportPluginsIfDirty()) {
            waitDuration =
                std::min(waitDuration.count() > 0 ? waitDuration * 2 : m_options.snapshotInterval, maxBackoff);
            continue;
        }

        const auto snapshot = CaptureLegacySnapshot();
        dcp::v1::ReportWorkerSnapshotResponse response;
        CallLegacySnapshot(snapshot, &response);
        const auto code = response.status().code();
        if (code == dcp::v1::OPERATION_CODE_OK) {
            UpdateMasterEpoch(response.master_epoch());
            waitDuration = m_options.snapshotInterval;
            continue;
        }
        if (code == dcp::v1::OPERATION_CODE_NOT_FOUND) {
            if (RecoverRegistration()) {
                std::lock_guard<bthread::Mutex> lock(m_mutex);
                m_reportDirty = true;
                ++m_reportGeneration;
            }
        } else if (code == dcp::v1::OPERATION_CODE_ALREADY_EXISTS || code == dcp::v1::OPERATION_CODE_INVALID_ARGUMENT) {
            PublishPermanentFailure(response.status().message());
            return;
        }
        waitDuration = std::min(waitDuration.count() > 0 ? waitDuration * 2 : m_options.snapshotInterval, maxBackoff);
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

dcp::master::v2::ReportPluginsRequest MasterSession::CapturePluginReport() const
{
    const worker::PluginProjection projection = m_plugins->CaptureProjection();
    std::map<PluginKey, std::string> namesByKey;
    for (const auto& instance : projection.plugins) {
        const PluginInfo& identity = instance.descriptor.identity;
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

dcp::v1::ReportWorkerSnapshotRequest MasterSession::CaptureLegacySnapshot()
{
    const worker::PluginProjection projection = m_plugins->CaptureProjection();
    dcp::v1::ReportWorkerSnapshotRequest request;
    request.set_endpoint(m_options.workerEndpoint);
    request.set_worker_instance_id(m_instanceId);
    for (const auto& instance : projection.plugins) {
        const bool hasCapabilities = !instance.descriptor.capabilities.empty();
        const bool hasModelMetadata =
            instance.descriptor.identity.key.type != PluginType::kModel || !instance.descriptor.modelInfoJson.empty();
        if (!hasCapabilities || !hasModelMetadata) {
            // v2 注册与临时 legacy 元数据补全是两个串行 RPC。只把已经补全的实例投影到
            // 旧发现快照，避免迁移窗口中的短暂中间态被 Master 当作永久合同错误。
            continue;
        }
        auto* snapshot = request.add_plugins();
        snapshot->set_instance_id(instance.instanceId);
        snapshot->set_rpc_endpoint(instance.rpcEndpoint);
        snapshot->set_process_id(instance.processId);
        auto* descriptor = snapshot->mutable_plugin_descriptor();
        descriptor->set_plugin_id(instance.descriptor.identity.key.id);
        descriptor->set_contract_digest(instance.descriptor.contractDigest);
        if (instance.descriptor.identity.key.type == PluginType::kHost) {
            descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
            for (const auto& capability : instance.descriptor.capabilities) {
                descriptor->mutable_host()->add_capabilities(capability);
            }
        } else {
            descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
            if (!instance.descriptor.capabilities.empty()) {
                descriptor->mutable_model()->set_algorithm(instance.descriptor.capabilities.front());
            }
            if (!instance.descriptor.modelInfoJson.empty()) {
                descriptor->mutable_model()->set_model_info_json(instance.descriptor.modelInfoJson);
            }
        }
    }
    const std::string fingerprint = request.SerializeAsString();
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    if (fingerprint != m_lastSnapshotFingerprint) {
        m_lastSnapshotFingerprint = fingerprint;
        ++m_snapshotRevision;
    }
    request.set_revision(m_snapshotRevision);
    return request;
}

void MasterSession::UpdateMasterEpoch(const std::string& masterEpoch)
{
    if (masterEpoch.empty()) {
        return;
    }
    std::lock_guard<bthread::Mutex> lock(m_mutex);
    m_masterEpoch = masterEpoch;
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
    ERRLOG("Worker 快照被永久拒绝：endpoint=%s message=%s", m_options.workerEndpoint.c_str(), message.c_str());
    brpc::AskToQuit();
}

}  // namespace dcp

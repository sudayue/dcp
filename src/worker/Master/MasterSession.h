/**
 * @file MasterSession.h
 * @brief Worker 到 Master 的控制面会话
 */

#ifndef DCP_WORKER_MASTER_MASTER_SESSION_H
#define DCP_WORKER_MASTER_MASTER_SESSION_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include <brpc/channel.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "master_control_v2.pb.h"
#include "worker_control.pb.h"

namespace dcp {

class PluginService;

/** @brief Worker 控制面会话配置 */
struct MasterSessionOptions
{
    std::string masterAddress;
    std::string workerEndpoint;
    std::string workerInstanceId;
    int maxConcurrency = 4;
    std::chrono::milliseconds snapshotInterval{5000};
    int rpcTimeoutMs = 3000;
    std::function<void(const std::string&)> permanentFailureCallback;
};

/**
 * @brief 维护 Worker 注册、心跳和 Plugin 投影上报
 *
 * 迁移窗口内仍向旧发现接口上报裁剪后的快照；R10 删除旧发现接口时一并删除。
 */
class MasterSession
{
public:
    explicit MasterSession(MasterSessionOptions options);
    ~MasterSession();

    MasterSession(const MasterSession&) = delete;
    MasterSession& operator=(const MasterSession&) = delete;

    bool Start(PluginService& plugins);
    void Stop();
    const std::string& InstanceId() const noexcept;
    std::string MasterEpoch() const;
    void NotifyPluginsChanged();

private:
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
    void CallLegacySnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                            dcp::v1::ReportWorkerSnapshotResponse* response);

    static void* ReportRoutine(void* argument);
    void RunReportLoop();
    bool WaitInterruptibly(std::chrono::milliseconds duration);
    bool RecoverRegistration();
    bool ReportPluginsIfDirty();
    dcp::master::v2::ReportPluginsRequest CapturePluginReport() const;
    dcp::v1::ReportWorkerSnapshotRequest CaptureLegacySnapshot();
    void UpdateMasterEpoch(const std::string& masterEpoch);
    void PublishPermanentFailure(const std::string& message);

    MasterSessionOptions m_options;
    std::string m_instanceId;
    brpc::Channel m_channel;
    std::unique_ptr<dcp::master::v2::MasterControlService_Stub> m_v2Stub;
    std::unique_ptr<dcp::v1::MasterWorkerControlService_Stub> m_legacyStub;
    PluginService* m_plugins = nullptr;

    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_condition;
    SessionPhase m_phase = SessionPhase::kCreated;
    bthread_t m_reportThread{};
    bool m_reportDirty = true;
    std::uint64_t m_reportGeneration = 1;
    std::string m_lastPluginFingerprint;
    std::uint64_t m_snapshotRevision = 0;
    std::string m_lastSnapshotFingerprint;
    std::string m_masterEpoch;
};

}  // namespace dcp

#endif  // DCP_WORKER_MASTER_MASTER_SESSION_H

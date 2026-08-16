/**
 * @file MasterSession.h
 * @brief Worker 到 Master 的控制面会话（C09.1-04 v2-only）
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

namespace dcp {

class PluginService;

/** @brief Worker 控制面会话配置 */
struct MasterSessionOptions
{
    std::string masterAddress;
    std::string workerEndpoint;
    std::string workerSessionId;
    int maxConcurrency = 4;
    std::chrono::milliseconds heartbeatInterval{5000};
    int rpcTimeoutMs = 3000;
    std::function<void(const std::string&)> permanentFailureCallback;
};

/**
 * @brief 维护 Worker 注册、心跳和 Plugin v2 逻辑投影上报
 *
 * ReportPlugins 是唯一 Plugin 控制面集合；心跳失败后重新注册并全量上报。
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
    const std::string& SessionId() const noexcept;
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

    static void* ReportRoutine(void* argument);
    void RunReportLoop();
    bool WaitInterruptibly(std::chrono::milliseconds duration);
    bool RecoverRegistration();
    bool ReportPluginsIfDirty();
    dcp::master::v2::ReportPluginsRequest CapturePluginReport() const;
    void PublishPermanentFailure(const std::string& message);

    MasterSessionOptions m_options;
    std::string m_sessionId;
    brpc::Channel m_channel;
    std::unique_ptr<dcp::master::v2::MasterControlService_Stub> m_v2Stub;
    PluginService* m_plugins = nullptr;

    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_condition;
    SessionPhase m_phase = SessionPhase::kCreated;
    bthread_t m_reportThread{};
    bool m_reportDirty = true;
    std::uint64_t m_reportGeneration = 1;
    std::string m_lastPluginFingerprint;
};

}  // namespace dcp

#endif  // DCP_WORKER_MASTER_MASTER_SESSION_H

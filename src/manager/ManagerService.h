/**
 * @file ManagerService.h
 * @brief Manager 核心服务头文件
 *
 * 负责作业提交、查询、取消，Worker 注册/心跳等核心编排逻辑。
 * 任务分发通过 bthread 同步 RPC 直接调用 Worker，由 brpc Channel
 * 内置的 timeout/retry/circuit_breaker/backup_request 处理传输可靠性。
 */

#ifndef DCP_MANAGER_MANAGER_SERVICE_H
#define DCP_MANAGER_MANAGER_SERVICE_H

#include <atomic>
#include <memory>
#include <string>

#include <brpc/channel.h>

#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

/** 任务分发 Channel 的可选配置，nullptr 表示使用生产默认值。 */
struct DispatchChannelOptions {
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
    int maxRetry = 3;
};

class ManagerService : public WorkerSchedulerApi {
public:
    /** 构造；channelOpts==nullptr 时使用生产默认超时。 */
    explicit ManagerService(const DispatchChannelOptions* channelOpts = nullptr);
    ~ManagerService();

    void SubmitJob(const std::string& inputPayload,
                   const std::string& requestId,
                   dcp::v1::SubmitJobResponse* response);

    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);
    void CancelJob(const std::string& jobId,
                   const std::string& reason,
                   dcp::v1::CancelJobResponse* response);

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;
    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response) override;
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

    JobRuntime* GetJobRuntime() { return m_jobRuntime.get(); }

private:
    struct TaskDispatchCtx {
        std::string taskId;
        std::string jobId;
        std::string payloadJson;
        brpc::Channel* channel;
        ManagerService* self;
    };

    bool InitChannel(const std::string& workerFile, const std::string& loadBalancer,
                     int connectTimeoutMs, int timeoutMs, int maxRetry);
    static void* TaskRoutine(void* arg);
    bool ValidateInputPayload(const std::string& payload, std::string* errorMsg) const;

    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<brpc::Channel> m_channel;
    std::atomic<int> m_runningBthreads{0};
};

}  // namespace dcp

#endif  // DCP_MANAGER_MANAGER_SERVICE_H

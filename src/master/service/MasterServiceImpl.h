/**
 * @file service/MasterServiceImpl.h
 * @brief Master 统一服务实现头文件
 *
 * 同时支持北向 HTTP API 和南向 RPC API，整合作业管理、任务分发、Worker 注册等核心逻辑。
 * brpc 的 json2pb 自动完成 JSON 与 protobuf 的双向转换。
 *
 * @see dcp::v1::MasterHttpService
 * @see dcp::JobRuntime
 */

#ifndef DCP_MASTER_MASTER_SERVICE_IMPL_H
#define DCP_MASTER_MASTER_SERVICE_IMPL_H

#include <atomic>
#include <memory>
#include <string>

#include <brpc/channel.h>

#include "MasterHttp.pb.h"
#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/SchedulerServiceModel.h"
#include "cleanup/ResultCleanup.h"

namespace dcp {

/**
 * @struct DispatchChannelOptions
 * @brief 任务分发 Channel 的配置选项
 */
struct DispatchChannelOptions {
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
    int maxRetry = 3;
};

/**
 * @class MasterServiceImpl
 * @brief Master 统一服务实现
 *
 * 同时处理北向 HTTP 请求和南向 RPC 请求，整合核心业务逻辑。
 */
class MasterServiceImpl : public dcp::v1::MasterHttpService, public WorkerSchedulerApi {
public:
    explicit MasterServiceImpl(
        const std::string& outputDir = "./outputs",
        int retentionHours = 24,
        const DispatchChannelOptions* channelOpts = nullptr);

    /** @brief 简化构造，仅指定 Channel 配置（供测试使用） */
    explicit MasterServiceImpl(const DispatchChannelOptions* channelOpts);

    ~MasterServiceImpl();

    // ========== 作业管理（同时支持 HTTP 和 RPC）==========

    void SubmitJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::SubmitJobRequest* request,
        dcp::v1::SubmitJobResponse* response,
        google::protobuf::Closure* done) override;

    void QueryJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::QueryJobRequest* request,
        dcp::v1::QueryJobResponse* response,
        google::protobuf::Closure* done) override;

    void CancelJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::CancelJobRequest* request,
        dcp::v1::CancelJobResponse* response,
        google::protobuf::Closure* done) override;

    void CleanupResults(
        google::protobuf::RpcController* controller,
        const dcp::v1::CleanupRequest* request,
        dcp::v1::CleanupResponse* response,
        google::protobuf::Closure* done) override;

    // ========== Worker 管理（南向 RPC）==========

    void RegisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::RegisterWorkerRequest* request,
        dcp::v1::RegisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    void UnregisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::UnregisterWorkerRequest* request,
        dcp::v1::UnregisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    // ========== WorkerSchedulerApi 接口 ==========

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;

    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

    /**
     * @brief 获取 JobRuntime 指针
     */
    JobRuntime* GetJobRuntime() { return m_jobRuntime.get(); }

    /**
     * @brief 提交作业（供测试和直接调用）
     */
    void SubmitJob(const std::string& inputPayload,
                   const std::string& requestId,
                   dcp::v1::SubmitJobResponse* response);

    /**
     * @brief 查询作业（供测试和直接调用）
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /**
     * @brief 取消作业（供测试和直接调用）
     */
    void CancelJob(const std::string& jobId, const std::string& reason,
                   dcp::v1::CancelJobResponse* response);

private:
    struct TaskDispatchCtx {
        std::string taskId;
        std::string jobId;
        std::string payloadJson;
        brpc::Channel* channel;
        MasterServiceImpl* self;
    };

    bool InitChannel(const std::string& workerFile, const std::string& loadBalancer,
                     int connectTimeoutMs, int timeoutMs, int maxRetry);
    static void* TaskRoutine(void* arg);
    bool ValidateInputPayload(const std::string& payload, std::string* errorMsg) const;

    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<brpc::Channel> m_channel;
    std::atomic<int> m_runningBthreads{0};
    ResultCleanup m_resultCleanup;
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_IMPL_H

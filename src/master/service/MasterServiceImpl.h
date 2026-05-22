/**
 * @file service/MasterServiceImpl.h
 * @brief Master 统一服务实现头文件
 *
 * 同时支持北向 HTTP API 和南向 RPC API。作业分发委托给 JobDispatcher，
 * 结果持久化委托给 ResultPersister。
 *
 * @see dcp::v1::MasterHttpService
 * @see dcp::JobDispatcher
 */

#ifndef DCP_MASTER_MASTER_SERVICE_IMPL_H
#define DCP_MASTER_MASTER_SERVICE_IMPL_H

#include <memory>
#include <string>

#include "MasterHttp.pb.h"
#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/WorkerSchedulerApi.h"
#include "service/DispatchChannelManager.h"
#include "service/JobDispatcher.h"
#include "ResultCleanup.h"
#include "executor/JobExecutor.h"
#include "service/FileWorkerRegistry.h"

namespace dcp {

extern const char* kRestfulMapping;

enum class RunMode {
    kStandalone,
    kDistributed
};

class MasterServiceImpl : public dcp::v1::MasterHttpService, public WorkerSchedulerApi {
public:
    explicit MasterServiceImpl();
    explicit MasterServiceImpl(const DispatchChannelOptions& channelOpts);

    ~MasterServiceImpl();

    void SetExecutor(std::unique_ptr<JobExecutor> executor);
    void SetOutputDir(const std::string& outputDir);

    bool IsLocalMode() const { return m_runMode == RunMode::kStandalone; }
    RunMode GetRunMode() const { return m_runMode; }

    bool Init();
    bool Init(const std::string& workerListPath);

    // ========== 作业管理（同时支持 HTTP 和 RPC）==========

    void SubmitJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::SubmitJobRequest* request,
        dcp::v1::SubmitJobResponse* response,
        google::protobuf::Closure* done) override;

    void Calculate(
        google::protobuf::RpcController* controller,
        const dcp::v1::CalculateRequest* request,
        dcp::v1::CalculateResponse* response,
        google::protobuf::Closure* done) override;

    void QueryJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::QueryJobRequest* request,
        dcp::v1::QueryJobResponse* response,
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

    void ListAlgorithms(
        google::protobuf::RpcController* controller,
        const dcp::v1::ListAlgorithmsRequest* request,
        dcp::v1::ListAlgorithmsResponse* response,
        google::protobuf::Closure* done) override;

    // ========== WorkerSchedulerApi 接口 ==========

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;

    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

    JobRuntime* GetJobRuntime() { return m_jobRuntime.get(); }

    void SubmitJob(const std::string& algorithm,
                   const std::string& inputPayload,
                   dcp::v1::SubmitJobResponse* response);

private:
    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<FileWorkerRegistry> m_workerRegistry;
    std::unique_ptr<JobDispatcher> m_jobDispatcher;
    std::unique_ptr<DispatchChannelManager> m_channelManager;
    RunMode m_runMode = RunMode::kDistributed;
    std::string m_outputDir;
    ResultCleanup m_resultCleanup;
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_IMPL_H

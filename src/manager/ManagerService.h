/**
 * @file ManagerService.h
 * @brief Manager 核心服务头文件
 */

#ifndef DCP_MANAGER_MANAGER_SERVICE_H
#define DCP_MANAGER_MANAGER_SERVICE_H

#include <atomic>
#include <memory>
#include <string>

#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

class TaskDispatcher;  // 前向声明

class ManagerService : public WorkerSchedulerApi {
public:
    ManagerService();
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
        ManagerService* self;
    };

    static void* TaskRoutine(void* arg);
    bool ValidateInputPayload(const std::string& payload, std::string* errorMsg) const;

    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<TaskDispatcher> m_dispatcher;
    std::atomic<int> m_runningBthreads{0};
};

}  // namespace dcp

#endif  // DCP_MANAGER_MANAGER_SERVICE_H

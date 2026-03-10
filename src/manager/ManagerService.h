/**
 * @file ManagerService.h
 * @brief Manager 核心服务头文件
 *
 * 本文件定义了 Manager 核心业务编排服务，统一北向和南向 API 为 protobuf 类型。
 * 不处理 HTTP 细节，不直接处理 JSON。
 *
 * @see dcp::JobRuntime
 * @see dcp::TaskDispatcher
 */

#ifndef DCP_MANAGER_MANAGER_SERVICE_H
#define DCP_MANAGER_MANAGER_SERVICE_H

#include <memory>
#include <string>

#include "dispatcher/TaskDispatcher.h"
#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

/**
 * @class ManagerService
 * @brief Manager 核心服务
 *
 * 负责作业提交、查询、取消，Worker 注册/心跳，任务结果上报等核心编排逻辑。
 * 北向和南向 API 均使用 protobuf 类型，无双重数据模型。
 *
 * 内部模块：
 * - JobRuntime: 作业运行时管理（Job/Task/Worker 状态）
 * - TaskDispatcher: 任务分发器
 */
class ManagerService : public WorkerSchedulerApi {
public:
    /**
     * @brief 构造函数
     */
    ManagerService();

    /**
     * @brief 析构函数
     */
    ~ManagerService();

    // ==================== 北向 API（protobuf 类型）====================

    /**
     * @brief 提交作业
     * @param inputPayload 输入负载 JSON 字符串
     * @param requestId 请求链路 ID
     * @param response 输出响应（由调用方分配）
     */
    void SubmitJob(const std::string& inputPayload, const std::string& requestId,
                   dcp::v1::SubmitJobResponse* response);

    /**
     * @brief 查询作业状态
     * @param jobId 作业 ID
     * @param response 输出响应（由调用方分配）
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /**
     * @brief 取消作业
     * @param jobId 作业 ID
     * @param reason 取消原因
     * @param response 输出响应（由调用方分配）
     */
    void CancelJob(const std::string& jobId, const std::string& reason,
                   dcp::v1::CancelJobResponse* response);

    // ==================== 南向 API（WorkerSchedulerApi 接口）====================

    /**
     * @brief 注册 Worker
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;

    /**
     * @brief 接收 Worker 心跳
     */
    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response) override;

    /**
     * @brief 注销 Worker
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

    /**
     * @brief 上报任务执行结果
     */
    void ReportTaskResult(const dcp::v1::ReportResultRequest& request,
                          dcp::v1::ReportResultResponse* response) override;

    // ==================== 访问器 ====================

    /**
     * @brief 获取作业运行时
     */
    JobRuntime* GetJobRuntime() { return m_jobRuntime.get(); }

    /**
     * @brief 获取任务分发器
     */
    TaskDispatcher* GetTaskDispatcher() { return m_taskDispatcher.get(); }

private:
    /**
     * @brief 校验输入负载
     */
    bool ValidateInputPayload(const std::string& payload, std::string* errorMsg) const;

    std::unique_ptr<JobRuntime> m_jobRuntime;           ///< 作业运行时
    std::unique_ptr<TaskDispatcher> m_taskDispatcher;   ///< 任务分发器
};

}  // namespace dcp

#endif  // DCP_MANAGER_MANAGER_SERVICE_H

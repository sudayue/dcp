/**
 * @file SchedulerServiceModel.h
 * @brief Worker 调度服务接口定义
 *
 * Worker 进程通过此接口与 Manager 交互。使用抽象接口便于测试时替换为 Mock。
 *
 * @see dcp::BrpcSchedulerClient
 * @see dcp::ManagerService
 */

#ifndef DCP_COMMON_SERVICE_SCHEDULER_SERVICE_MODEL_H
#define DCP_COMMON_SERVICE_SCHEDULER_SERVICE_MODEL_H

#include "scheduler.pb.h"

namespace dcp {

/**
 * @class WorkerSchedulerApi
 * @brief Worker 调度服务接口（protobuf 类型）
 *
 * 定义 Worker 与 Manager 交互的南向 API，包括注册、心跳、注销、结果上报。
 * 生产环境由 BrpcSchedulerClient 实现，测试环境可替换为内存实现。
 */
class WorkerSchedulerApi {
public:
    virtual ~WorkerSchedulerApi() = default;

    /**
     * @brief 注册 Worker
     * @param request 注册请求
     * @param response 注册响应
     */
    virtual void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                dcp::v1::RegisterWorkerResponse* response) = 0;

    /**
     * @brief 发送心跳
     * @param request 心跳请求
     * @param response 心跳响应
     */
    virtual void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                           dcp::v1::HeartbeatResponse* response) = 0;

    /**
     * @brief 注销 Worker
     * @param request 注销请求
     * @param response 注销响应
     */
    virtual void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                  dcp::v1::UnregisterWorkerResponse* response) = 0;

    /**
     * @brief 上报任务执行结果
     * @param request 结果上报请求
     * @param response 结果上报响应
     */
    virtual void ReportTaskResult(const dcp::v1::ReportResultRequest& request,
                                  dcp::v1::ReportResultResponse* response) = 0;
};

}  // namespace dcp

#endif  // DCP_COMMON_SERVICE_SCHEDULER_SERVICE_MODEL_H

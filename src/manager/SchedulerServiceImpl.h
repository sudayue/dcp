/**
 * @file SchedulerServiceImpl.h
 * @brief Manager 南向 RPC 服务实现头文件
 *
 * Worker 进程通过 baidu_std RPC 与 Manager 交互。本服务作为薄代理，
 * 将所有 RPC 调用直接转发给 ManagerService，无额外业务逻辑。
 *
 * @see dcp::v1::SchedulerService
 * @see dcp::ManagerService
 */

#ifndef DCP_MANAGER_SCHEDULER_SERVICE_IMPL_H
#define DCP_MANAGER_SCHEDULER_SERVICE_IMPL_H

#include <string>

#include "ManagerService.h"
#include "scheduler.pb.h"

namespace brpc {
class Controller;
}

namespace dcp {

/**
 * @class SchedulerServiceImpl
 * @brief Manager 南向 RPC 服务实现（薄代理）
 *
 * 实现 SchedulerService proto 定义，将 Worker 的注册、心跳、结果上报、
 * 以及 Manager 的作业提交/查询/取消等 RPC 调用转发给 ManagerService。
 */
class SchedulerServiceImpl : public dcp::v1::SchedulerService {
public:
    /**
     * @brief 构造函数
     * @param managerService Manager 核心服务指针（非拥有）
     */
    explicit SchedulerServiceImpl(ManagerService* managerService);

    /**
     * @brief 默认构造函数
     * managerService 需后续通过 SetManagerService 设置
     */
    SchedulerServiceImpl();

    /**
     * @brief 析构函数
     */
    ~SchedulerServiceImpl();

    /**
     * @brief 设置 Manager 核心服务
     * @param managerService Manager 核心服务指针
     */
    void SetManagerService(ManagerService* managerService) { m_managerService = managerService; }

    /**
     * @brief 提交作业（RPC）
     */
    void SubmitJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::SubmitJobRequest* request,
        dcp::v1::SubmitJobResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 查询作业（RPC）
     */
    void QueryJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::QueryJobRequest* request,
        dcp::v1::QueryJobResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 取消作业（RPC）
     */
    void CancelJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::CancelJobRequest* request,
        dcp::v1::CancelJobResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 注册 Worker（RPC）
     */
    void RegisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::RegisterWorkerRequest* request,
        dcp::v1::RegisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 心跳（RPC）
     */
    void Heartbeat(
        google::protobuf::RpcController* controller,
        const dcp::v1::HeartbeatRequest* request,
        dcp::v1::HeartbeatResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 注销 Worker（RPC）
     */
    void UnregisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::UnregisterWorkerRequest* request,
        dcp::v1::UnregisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 上报任务结果（RPC）
     */
    void ReportResult(
        google::protobuf::RpcController* controller,
        const dcp::v1::ReportResultRequest* request,
        dcp::v1::ReportResultResponse* response,
        google::protobuf::Closure* done) override;

private:
    ManagerService* m_managerService;  ///< Manager 核心服务（非拥有）
};

}  // namespace dcp

#endif  // DCP_MANAGER_SCHEDULER_SERVICE_IMPL_H

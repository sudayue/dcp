/**
 * @file ManagerServiceImpl.h
 * @brief Manager 统一服务实现头文件
 *
 * 同时支持北向 HTTP API 和南向 RPC API。
 * brpc 的 json2pb 自动完成 JSON 与 protobuf 的双向转换。
 *
 * @see dcp::v1::ManagerHttpService
 * @see dcp::ManagerService
 */

#ifndef DCP_MANAGER_MANAGER_SERVICE_IMPL_H
#define DCP_MANAGER_MANAGER_SERVICE_IMPL_H

#include <string>

#include "ManagerHttp.pb.h"
#include "cleanup/ResultCleanup.h"

namespace dcp {

class ManagerService;

/**
 * @class ManagerServiceImpl
 * @brief Manager 统一服务实现
 *
 * 同时处理北向 HTTP 请求和南向 RPC 请求。
 * brpc json2pb 自动反序列化为 protobuf，调用 ManagerService，
 * 再将 protobuf 响应序列化为 JSON 返回（HTTP）或直接返回（RPC）。
 */
class ManagerServiceImpl : public dcp::v1::ManagerHttpService {
public:
    /**
     * @brief 构造函数
     * @param managerService Manager 核心服务指针（非拥有）
     * @param outputDir 结果文件输出目录
     * @param retentionHours 结果保留小时数
     */
    explicit ManagerServiceImpl(
        ManagerService* managerService,
        const std::string& outputDir = "./outputs",
        int retentionHours = 24);

    /**
     * @brief 默认构造函数
     * managerService 需后续通过 SetManagerService 设置
     */
    ManagerServiceImpl()
        : m_managerService(nullptr),
          m_resultCleanup("./outputs", 24) {}

    /**
     * @brief 设置 Manager 核心服务
     * @param managerService Manager 核心服务指针
     */
    void SetManagerService(ManagerService* managerService) { m_managerService = managerService; }

    // ========== 作业管理（同时支持 HTTP 和 RPC）==========

    /**
     * @brief 提交作业
     * @param controller RPC 控制器
     * @param request 提交作业请求
     * @param response 提交作业响应
     * @param done 完成回调
     */
    void SubmitJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::SubmitJobRequest* request,
        dcp::v1::SubmitJobResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 查询作业
     * @param controller RPC 控制器
     * @param request 查询请求
     * @param response 查询响应
     * @param done 完成回调
     */
    void QueryJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::QueryJobRequest* request,
        dcp::v1::QueryJobResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 取消作业
     * @param controller RPC 控制器
     * @param request 取消请求
     * @param response 取消响应
     * @param done 完成回调
     */
    void CancelJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::CancelJobRequest* request,
        dcp::v1::CancelJobResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 清理过期结果文件
     * @param controller RPC 控制器
     * @param request 清理请求
     * @param response 清理响应
     * @param done 完成回调
     */
    void CleanupResults(
        google::protobuf::RpcController* controller,
        const dcp::v1::CleanupRequest* request,
        dcp::v1::CleanupResponse* response,
        google::protobuf::Closure* done) override;

    // ========== Worker 管理（南向 RPC）==========

    /**
     * @brief 注册 Worker
     */
    void RegisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::RegisterWorkerRequest* request,
        dcp::v1::RegisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief Worker 心跳
     */
    void Heartbeat(
        google::protobuf::RpcController* controller,
        const dcp::v1::HeartbeatRequest* request,
        dcp::v1::HeartbeatResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 注销 Worker
     */
    void UnregisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::UnregisterWorkerRequest* request,
        dcp::v1::UnregisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 上报任务结果
     */
    void ReportResult(
        google::protobuf::RpcController* controller,
        const dcp::v1::ReportResultRequest* request,
        dcp::v1::ReportResultResponse* response,
        google::protobuf::Closure* done) override;

private:
    ManagerService* m_managerService;  ///< Manager 核心服务（非拥有）
    ResultCleanup m_resultCleanup;     ///< 结果文件清理器
};

}  // namespace dcp

#endif  // DCP_MANAGER_MANAGER_SERVICE_IMPL_H

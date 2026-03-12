/**
 * @file service/MasterServiceImpl.h
 * @brief Master 统一服务实现头文件
 *
 * 同时支持北向 HTTP API 和南向 RPC API。
 * brpc 的 json2pb 自动完成 JSON 与 protobuf 的双向转换。
 *
 * @see dcp::v1::MasterHttpService
 * @see dcp::MasterService
 */

#ifndef DCP_MASTER_MASTER_SERVICE_IMPL_H
#define DCP_MASTER_MASTER_SERVICE_IMPL_H

#include <string>
#include <memory>

#include "MasterHttp.pb.h"
#include "service/MasterService.h"
#include "cleanup/ResultCleanup.h"

namespace dcp {

/**
 * @class MasterServiceImpl
 * @brief Master 统一服务实现
 *
 * 同时处理北向 HTTP 请求和南向 RPC 请求。
 * brpc json2pb 自动反序列化为 protobuf，调用 MasterService，
 * 再将 protobuf 响应序列化为 JSON 返回（HTTP）或直接返回（RPC）。
 */
class MasterServiceImpl : public dcp::v1::MasterHttpService {
public:
    /**
     * @brief 构造函数
     * @param outputDir 结果文件输出目录
     * @param retentionHours 结果保留小时数
     * @param channelOpts 分发 Channel 配置，nullptr 使用生产默认
     */
    explicit MasterServiceImpl(
        const std::string& outputDir = "./outputs",
        int retentionHours = 24,
        const DispatchChannelOptions* channelOpts = nullptr);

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
     * @brief 获取 Master 核心服务引用
     * @return MasterService 引用
     */
    MasterService& GetMasterService() { return *m_masterService; }

    /**
     * @brief 获取 Master 核心服务指针
     * @return MasterService 指针
     */
    MasterService* GetMasterServicePtr() { return m_masterService.get(); }

private:
    std::unique_ptr<MasterService> m_masterService;  ///< Master 核心服务（拥有）
    ResultCleanup m_resultCleanup;     ///< 结果文件清理器
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_IMPL_H

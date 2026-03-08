/**
 * @file ManagerHttpServiceImpl.h
 * @brief Manager 北向 HTTP 服务实现头文件
 *
 * 作为 HTTP+JSON 与 ManagerService（protobuf 类型）之间的薄适配层。
 * brpc 的 json2pb 自动完成 JSON 与 protobuf 的双向转换。
 *
 * @see dcp::v1::ManagerHttpService
 * @see dcp::ManagerService
 */

#ifndef DCP_MANAGER_MANAGER_HTTP_SERVICE_IMPL_H
#define DCP_MANAGER_MANAGER_HTTP_SERVICE_IMPL_H

#include <string>

#include "ManagerHttp.pb.h"
#include "cleanup/ResultCleanup.h"

namespace brpc {
class Controller;
}

namespace dcp {

class ManagerService;

/**
 * @class ManagerHttpServiceImpl
 * @brief Manager 北向 HTTP 服务实现
 *
 * 薄适配层：接收 HTTP 请求，brpc json2pb 自动反序列化为 protobuf，
 * 调用 ManagerService，再将 protobuf 响应序列化为 JSON 返回。
 */
class ManagerHttpServiceImpl : public dcp::v1::ManagerHttpService {
public:
    /**
     * @brief 构造函数
     * @param managerService Manager 核心服务指针（非拥有）
     * @param outputDir 结果文件输出目录
     * @param retentionHours 结果保留小时数
     */
    explicit ManagerHttpServiceImpl(
        ManagerService* managerService,
        const std::string& outputDir = "./outputs",
        int retentionHours = 24);

    /**
     * @brief 默认构造函数
     * managerService 需后续通过 SetManagerService 设置
     */
    ManagerHttpServiceImpl()
        : m_managerService(nullptr),
          m_resultCleanup("./outputs", 24) {}

    /**
     * @brief 设置 Manager 核心服务
     * @param managerService Manager 核心服务指针
     */
    void SetManagerService(ManagerService* managerService) { m_managerService = managerService; }

    /**
     * @brief 提交作业（HTTP POST /api/v1/jobs/bellhop-tl）
     * @param controller RPC 控制器
     * @param request 提交作业请求（由 brpc json2pb 从 JSON 反序列化）
     * @param response 提交作业响应（由 brpc 序列化为 JSON 返回）
     * @param done 完成回调
     */
    void SubmitJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::HttpSubmitJobRequest* request,
        dcp::v1::HttpSubmitJobResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 查询作业（HTTP GET /api/v1/jobs/{jobId}）
     * @param controller RPC 控制器
     * @param request 查询请求（jobId 可从 URI 路径提取）
     * @param response 查询响应
     * @param done 完成回调
     */
    void QueryJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::QueryJobRequest* request,
        dcp::v1::HttpQueryJobResponse* response,
        google::protobuf::Closure* done) override;

    /**
     * @brief 取消作业（HTTP POST /api/v1/jobs/cancel）
     * @param controller RPC 控制器
     * @param request 取消请求
     * @param response 取消响应
     * @param done 完成回调
     */
    void CancelJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::HttpCancelJobRequest* request,
        dcp::v1::HttpCancelJobResponse* response,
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

private:
    /**
     * @brief 解析请求 ID（优先从 X-Request-Id 头获取）
     * @param controller HTTP 控制器
     * @return 请求 ID 字符串
     */
    std::string ResolveRequestId(const brpc::Controller& controller) const;

    ManagerService* m_managerService;  ///< Manager 核心服务（非拥有）
    ResultCleanup m_resultCleanup;     ///< 结果文件清理器
};

}  // namespace dcp

#endif  // DCP_MANAGER_MANAGER_HTTP_SERVICE_IMPL_H

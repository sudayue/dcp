/**
 * @file WorkerSchedulerClient.h
 * @brief Worker 调度客户端头文件
 *
 * Worker 通过本客户端与 Master 进行 RPC 通信，直接使用 protobuf 类型。
 *
 * @section design 设计概述
 *
 * WorkerSchedulerClient 实现 WorkerSchedulerApi 接口，通过 brpc 框架与 Master 的
 * MasterHttpService 进行 RPC 通信。采用 baidu_std 协议，支持高可用特性。
 *
 * @section ha 高可用配置
 *
 * 客户端内置以下高可用机制：
 * - **熔断器**：Master 故障时自动隔离，防止雪崩
 * - **重试机制**：最多重试 3 次，提升请求成功率
 * - **健康检查**：通过 /health 接口检测 Master 存活状态
 * - **连接超时**：1 秒连接超时，3 秒请求超时
 *
 * @see dcp::WorkerSchedulerApi
 * @see dcp::v1::MasterHttpService
 */

#ifndef DCP_WORKER_RUNTIME_WORKER_SCHEDULER_CLIENT_H
#define DCP_WORKER_RUNTIME_WORKER_SCHEDULER_CLIENT_H

#include <cstdint>
#include <memory>
#include <string>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include "Job/JobModel.h"
#include "MasterHttp.pb.h"

namespace dcp {

/**
 * @class WorkerSchedulerClient
 * @brief Worker 调度客户端
 *
 * 通过 baidu_std RPC 与 Master 的 MasterHttpService 通信。
 *
 * @section thread_safety 线程安全
 *
 * 该类线程安全，可被多线程并发调用。brpc::Channel 和 Stub 内部已实现线程安全。
 *
 * @section usage 使用示例
 *
 * @code
 * WorkerSchedulerClient client;
 * if (client.Init("127.0.0.1:8710")) {
 *     RegisterWorkerRequest request;
 *     RegisterWorkerResponse response;
 *     client.RegisterWorker(request, &response);
 * }
 * @endcode
 */
class WorkerSchedulerClient
{
public:
    /**
     * @brief 构造函数
     */
    WorkerSchedulerClient();

    /**
     * @brief 初始化客户端
     *
     * 初始化 brpc Channel 并创建 RPC Stub。配置高可用参数：
     * - 协议：baidu_std
     * - 连接超时：1000ms
     * - 请求超时：3000ms
     * - 熔断器：启用
     * - 重试次数：3
     * - 健康检查：/health 接口，超时 500ms
     *
     * @param masterAddress Master 地址（如 "127.0.0.1:8710"）
     * @return true 初始化成功
     * @return false 初始化失败（地址解析错误等）
     */
    bool Init(const std::string& masterAddress, std::string controlPlaneSecret = {});

    // ==================== WorkerSchedulerApi 接口实现 ====================

    /**
     * @brief 注册 Worker 到 Master
     *
     * @param request 注册请求，包含 Worker 端点地址
     * @param response 注册响应，包含错误码和消息
     *
     * @note 如果 Stub 未初始化，响应将设置 kUnavailable 错误码
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response);

    /**
     * @brief 从 Master 注销 Worker
     *
     * @param request 注销请求，包含 Worker 端点地址
     * @param response 注销响应，包含错误码和消息
     *
     * @note 如果 Stub 未初始化，响应将设置 kUnavailable 错误码
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request, dcp::v1::UnregisterWorkerResponse* response);

    /**
     * @brief 上报 Worker 当前支持的算法列表到 Master
     *
     * 插件 RegisterModel/UnregisterModel 后，Worker 聚合 PluginRegistry 中所有 function
     * 上报 Master，供 ListAlgorithms 查询。本调用本身阻塞（同步 RPC，超时 3s），
     * 调用方 WorkerApp 在独立 bthread 中调用以免拖住插件注册 RPC 响应。失败仅告警，
     * 不影响插件注册本身。
     */
    void UpdateWorkerAlgorithms(const dcp::v1::UpdateWorkerAlgorithmsRequest& request,
                                dcp::v1::UpdateWorkerAlgorithmsResponse* response);

    /** @brief 上报 Worker 当前完整插件快照 */
    void ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                              dcp::v1::ReportWorkerSnapshotResponse* response);

private:
    /**
     * @brief RPC 调用通用模板
     *
     * 封装 stub 检查 → Controller 创建 → RPC 调用 → 失败处理流程，
     * 消除 RegisterWorker / UnregisterWorker 的结构重复。
     */
    template <typename Req, typename Resp>
    void CallRpc(void (dcp::v1::MasterHttpService_Stub::*method)(google::protobuf::RpcController*, const Req*, Resp*,
                                                                 google::protobuf::Closure*),
                 const Req& request, Resp* response);

    brpc::Channel m_channel;                                  ///< brpc 通道，线程安全
    std::unique_ptr<dcp::v1::MasterHttpService_Stub> m_stub;  ///< RPC Stub，由 Channel 创建
    std::string m_controlPlaneSecret;                         ///< Worker→Master 控制面 HMAC 密钥
};

// ==================== 模板实现（头文件内，支持跨翻译单元调用） ====================

template <typename Req, typename Resp>
void WorkerSchedulerClient::CallRpc(void (dcp::v1::MasterHttpService_Stub::*method)(google::protobuf::RpcController*,
                                                                                    const Req*, Resp*,
                                                                                    google::protobuf::Closure*),
                                    const Req& request, Resp* response)
{
    if (!m_stub) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message("scheduler client not initialized");
        return;
    }
    brpc::Controller cntl;
    ((*m_stub).*method)(&cntl, &request, response, nullptr);
    if (cntl.Failed()) {
        response->set_code(static_cast<int>(ErrorCode::kUnavailable));
        response->set_message(cntl.ErrorText());
    }
}

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_WORKER_SCHEDULER_CLIENT_H

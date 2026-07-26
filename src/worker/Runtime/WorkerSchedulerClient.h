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
 * - **重试机制**：默认最多重试 3 次，可由 Worker YAML 覆盖
 * - **健康检查**：通过 /health 接口检测 Master 存活状态
 * - **连接超时**：默认 1 秒连接超时、3 秒请求超时，可由 Worker YAML 覆盖
 *
 * @see dcp::WorkerSchedulerApi
 * @see dcp::v1::MasterHttpService
 */

#ifndef DCP_WORKER_RUNTIME_WORKER_SCHEDULER_CLIENT_H
#define DCP_WORKER_RUNTIME_WORKER_SCHEDULER_CLIENT_H

#include <memory>
#include <string>

#include <brpc/channel.h>
#include <brpc/controller.h>

#include "worker_control.pb.h"

namespace dcp {

inline constexpr int kLegacySchedulerUnavailableCode = 2002;

struct WorkerSchedulerClientOptions
{
    int connectTimeoutMs = 1000;     ///< Master Channel 建连超时（ms）
    int rpcTimeoutMs = 3000;         ///< Master 控制 RPC deadline（ms）
    int maxRetry = 3;                ///< Master Channel 自动重试次数
    int healthCheckTimeoutMs = 500;  ///< Master Channel 健康检查超时（ms）
};

struct SchedulerRpcResult
{
    bool transportSucceeded = false;  ///< 是否完成本地 RPC 传输
    int businessCode = 0;             ///< 对端返回的业务状态码
    std::string message;              ///< 传输或业务错误描述
};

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
    explicit WorkerSchedulerClient(WorkerSchedulerClientOptions options = {});

    /**
     * @brief 初始化客户端
     *
     * 初始化 brpc Channel 并创建 RPC Stub。配置高可用参数：
     * - 协议：baidu_std
     * - 连接超时：默认 1000ms，可配置
     * - 请求超时：默认 3000ms，可配置
     * - 熔断器：启用
     * - 重试次数：默认 3，可配置
     * - 健康检查：/health 接口，默认超时 500ms，可配置
     *
     * @param masterControlAddress Master 地址（如 "127.0.0.1:8710"）
     * @return true 初始化成功
     * @return false 初始化失败（地址解析错误等）
     */
    bool Init(const std::string& masterControlAddress);

    // ==================== WorkerSchedulerApi 接口实现 ====================

    /**
     * @brief 注册 Worker 到 Master
     *
     * @param request 注册请求，包含 Worker 端点地址
     * @param response 注册响应，包含错误码和消息
     *
     * @note 如果 Stub 未初始化，响应将设置 kUnavailable 错误码
     */
    SchedulerRpcResult RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                                      dcp::v1::RegisterWorkerResponse* response);

    /**
     * @brief 从 Master 注销 Worker
     *
     * @param request 注销请求，包含 Worker 端点地址
     * @param response 注销响应，包含错误码和消息
     *
     * @note 如果 Stub 未初始化，响应将设置 kUnavailable 错误码
     */
    SchedulerRpcResult UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                                        dcp::v1::UnregisterWorkerResponse* response);

    /** @brief 上报 Worker 当前完整插件快照 */
    SchedulerRpcResult ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                            dcp::v1::ReportWorkerSnapshotResponse* response);

    /** @brief 上报异步任务状态变化事件 */
    SchedulerRpcResult ReportJobEvent(const dcp::v1::ReportJobEventRequest& request,
                                      dcp::v1::ReportJobEventResponse* response, int timeoutMs = 0);

private:
    /**
     * @brief RPC 调用通用模板
     *
     * 封装 stub 检查 → Controller 创建 → RPC 调用 → 失败处理流程，
     * 消除 RegisterWorker / UnregisterWorker 的结构重复。
     */
    template <typename Req, typename Resp>
    bool CallRpc(void (dcp::v1::MasterWorkerControlService_Stub::*method)(google::protobuf::RpcController*, const Req*,
                                                                          Resp*, google::protobuf::Closure*),
                 const Req& request, Resp* response);

    brpc::Channel m_channel;                                           ///< brpc 通道，线程安全
    std::unique_ptr<dcp::v1::MasterWorkerControlService_Stub> m_stub;  ///< RPC Stub，由 Channel 创建
    WorkerSchedulerClientOptions m_options;
};

// ==================== 模板实现（头文件内，支持跨翻译单元调用） ====================

template <typename Req, typename Resp>
bool WorkerSchedulerClient::CallRpc(
    void (dcp::v1::MasterWorkerControlService_Stub::*method)(google::protobuf::RpcController*, const Req*, Resp*,
                                                             google::protobuf::Closure*),
    const Req& request, Resp* response)
{
    if (!m_stub) {
        response->set_code(kLegacySchedulerUnavailableCode);
        response->set_message("调度客户端未初始化");
        return false;
    }
    brpc::Controller cntl;
    cntl.set_timeout_ms(m_options.rpcTimeoutMs);
    ((*m_stub).*method)(&cntl, &request, response, nullptr);
    if (cntl.Failed()) {
        response->set_code(kLegacySchedulerUnavailableCode);
        response->set_message("Master 控制 RPC 失败：" + cntl.ErrorText());
        return false;
    }
    return true;
}

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_WORKER_SCHEDULER_CLIENT_H

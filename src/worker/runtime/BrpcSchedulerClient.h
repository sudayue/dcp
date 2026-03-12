/**
 * @file BrpcSchedulerClient.h
 * @brief 基于 brpc 的调度客户端头文件
 *
 * Worker 通过本客户端与 Master 进行 RPC 通信，直接使用 protobuf 类型。
 *
 * @section design 设计概述
 *
 * BrpcSchedulerClient 实现 WorkerSchedulerApi 接口，通过 brpc 框架与 Master 的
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

#ifndef DCP_WORKER_RUNTIME_BRPC_SCHEDULER_CLIENT_H
#define DCP_WORKER_RUNTIME_BRPC_SCHEDULER_CLIENT_H

#include <cstdint>
#include <memory>
#include <string>

#include <brpc/channel.h>
#include "MasterHttp.pb.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

/**
 * @class BrpcSchedulerClient
 * @brief 基于 brpc 的调度客户端
 *
 * 实现 WorkerSchedulerApi 接口，通过 baidu_std RPC 与 Master 的 MasterHttpService 通信。
 *
 * @section thread_safety 线程安全
 *
 * 该类线程安全，可被多线程并发调用。brpc::Channel 和 Stub 内部已实现线程安全。
 *
 * @section usage 使用示例
 *
 * @code
 * BrpcSchedulerClient client;
 * if (client.Init("127.0.0.1:8710")) {
 *     RegisterWorkerRequest request;
 *     RegisterWorkerResponse response;
 *     client.RegisterWorker(request, &response);
 * }
 * @endcode
 */
class BrpcSchedulerClient : public WorkerSchedulerApi {
public:
    /**
     * @brief 构造函数
     *
     * 初始化心跳间隔为默认值 5 秒。
     */
    BrpcSchedulerClient();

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
    bool Init(const std::string& masterAddress);

    /**
     * @brief 获取最后注册时的心跳间隔（秒）
     *
     * 返回 Master 在注册响应中指定的心跳间隔，用于指导心跳定时器周期。
     *
     * @return uint32_t 心跳间隔（秒），默认 5 秒
     */
    uint32_t LastHeartbeatIntervalSec() const;

    // ==================== WorkerSchedulerApi 接口实现 ====================

    /**
     * @brief 注册 Worker 到 Master
     *
     * @param request 注册请求，包含 Worker 端点地址
     * @param response 注册响应，包含错误码和消息
     *
     * @note 如果 Stub 未初始化，响应将设置 kUnavailable 错误码
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;

    /**
     * @brief 发送心跳到 Master
     *
     * @param request 心跳请求，包含 Worker 端点地址
     * @param response 心跳响应，包含错误码和消息
     *
     * @note 如果 Stub 未初始化，响应将设置 kUnavailable 错误码
     */
    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response) override;

    /**
     * @brief 从 Master 注销 Worker
     *
     * @param request 注销请求，包含 Worker 端点地址
     * @param response 注销响应，包含错误码和消息
     *
     * @note 如果 Stub 未初始化，响应将设置 kUnavailable 错误码
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

private:
    brpc::Channel m_channel;                                   ///< brpc 通道，线程安全
    std::unique_ptr<dcp::v1::MasterHttpService_Stub> m_stub;   ///< RPC Stub，由 Channel 创建
    uint32_t m_lastHeartbeatIntervalSec;                       ///< 最后心跳间隔（秒），默认 5 秒
};

}  // namespace dcp

#endif  // DCP_WORKER_RUNTIME_BRPC_SCHEDULER_CLIENT_H

/**
 * @file PluginClient.h
 * @brief 调用已选定 Plugin 实例的 RPC Client
 */

#ifndef DCP_WORKER_PLUGIN_CLIENT_PLUGIN_CLIENT_H
#define DCP_WORKER_PLUGIN_CLIENT_PLUGIN_CLIENT_H

#include <chrono>
#include <memory>
#include <string>

#include <brpc/controller.h>

#include "PluginChannelPool.h"
#include "plugin_runtime.pb.h"

namespace dcp {

struct PluginRpcResult
{
    bool succeeded = false;    ///< 是否完成 RPC 传输
    std::string errorMessage;  ///< Channel 或 RPC 传输错误
};

/**
 * @class PluginClient
 * @brief 只对调用方显式指定的 PluginRoute 发起 Runtime RPC
 */
class PluginClient
{
public:
    /** @brief 创建 Client @param channelPool 借用的 Plugin Channel 缓存池 */
    explicit PluginClient(PluginChannelPool& channelPool);

    /** @brief 对显式实例执行注册握手 */
    PluginRpcResult Handshake(const PluginRoute& route, std::chrono::milliseconds timeout,
                              dcp::plugin::v1::PluginHandshakeResponse* response);
    /** @brief 对显式实例执行同步计算 */
    PluginRpcResult CalculateExecution(const PluginRoute& route, const std::string& payloadJson,
                                       dcp::plugin::v1::CalculateExecutionResponse* response);
    /** @brief 对显式实例启动异步 Execution */
    PluginRpcResult StartExecution(const PluginRoute& route, const std::string& jobId, const std::string& payloadJson,
                                   dcp::plugin::v1::StartExecutionResponse* response);
    /** @brief 从显式实例查询异步 Execution */
    PluginRpcResult GetExecution(const PluginRoute& route, const std::string& jobId,
                                 dcp::plugin::v1::GetExecutionResponse* response);
    /** @brief 对显式实例执行健康探测 */
    PluginRpcResult HealthCheck(const PluginRoute& route, std::chrono::milliseconds timeout,
                                dcp::plugin::v1::PluginHealthCheckResponse* response);

private:
    /** @brief 获取显式实例通道，失败时写入 result */
    std::shared_ptr<PluginChannelEntry> GetChannel(const PluginRoute& route, PluginRpcResult* result);
    static PluginRpcResult ControllerResult(const brpc::Controller& controller);

    PluginChannelPool& m_channelPool;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_CLIENT_PLUGIN_CLIENT_H

/**
 * @file PluginRuntime.h
 * @brief 统一的 Plugin 进程运行时：RPC 服务 + 同步/异步执行 + 容量控制
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H
#define DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H

#include <cstddef>
#include <memory>
#include <string>

#include "plugin_runtime.pb.h"
#include "plugins/Core/PluginExecutor.h"

namespace dcp::plugin {

struct PluginRuntimeOptions
{
    std::string routeKey;
    std::string instanceId;
    std::string pluginVersion;
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};

/**
 * @class PluginRuntime
 * @brief Model/Host 共享的唯一 Plugin Runtime RPC 实现
 *
 * 执行合同：
 * - 同步和异步共享 maxRunning 并发上限
 * - 排队共享 maxQueued 队列深度
 * - FIFO 调度
 * - 重复 execution_id 拒绝
 * - Payload/Result 有大小边界
 * - Stop 取消排队、等待运行中任务、拒绝新请求
 */
class PluginRuntime final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options);
    ~PluginRuntime() override;

    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

    void Handshake(google::protobuf::RpcController* controller, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override;

    void CalculateExecution(google::protobuf::RpcController* controller,
                            const dcp::plugin::v1::CalculateExecutionRequest* request,
                            dcp::plugin::v1::CalculateExecutionResponse* response,
                            google::protobuf::Closure* done) override;

    void StartExecution(google::protobuf::RpcController* controller,
                        const dcp::plugin::v1::StartExecutionRequest* request,
                        dcp::plugin::v1::StartExecutionResponse* response, google::protobuf::Closure* done) override;

    void GetExecution(google::protobuf::RpcController* controller, const dcp::plugin::v1::GetExecutionRequest* request,
                      dcp::plugin::v1::GetExecutionResponse* response, google::protobuf::Closure* done) override;

    void HealthCheck(google::protobuf::RpcController* controller,
                     const dcp::plugin::v1::PluginHealthCheckRequest* request,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override;

    /** @brief 停止运行时：取消排队、等待运行中任务完成、拒绝新请求 */
    void Stop();

    const std::string& RouteKey() const noexcept;
    const std::string& InstanceId() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H

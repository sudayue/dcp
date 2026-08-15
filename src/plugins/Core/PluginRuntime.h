/**
 * @file PluginRuntime.h
 * @brief 统一的 Plugin 进程运行时：RPC 服务、执行调度与有界终态保留
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H
#define DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include "plugin_runtime.pb.h"
#include "plugins/Core/PluginExecutor.h"

namespace dcp::plugin {

struct PluginRuntimeOptions
{
    std::string instanceId;
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;

    // 终态仅用于覆盖 Worker 的查询/重试窗口，不作为永久结果仓库。
    std::chrono::milliseconds terminalRetention{10 * 60 * 1000};
    std::size_t maxTerminalExecutions = 1024;
    std::size_t maxTotalResultBytes = 256 * 1024 * 1024;
    std::size_t cleanupBatchSize = 64;
    std::function<std::chrono::steady_clock::time_point()> clockNow;
};

/**
 * @class PluginRuntime
 * @brief Model/Host 共享的唯一 Plugin Runtime RPC 实现
 *
 * 执行合同：
 * - 同步和异步共享 maxRunning 并发上限；
 * - 所有等待执行的请求共享 maxQueued；
 * - 重复 execution_id 在保留窗口内拒绝；
 * - Payload、单条 Result、终态数量和结果总字节均有边界；
 * - Stop 取消排队、等待运行中任务并拒绝新请求。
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

    /**
     * @brief 通过共享准入、Executor 与结果校验执行一次同步计算
     * @param data JSON 文本输入
     * @return 协议无关的计算结果
     */
    PluginCalculateResult Calculate(std::string_view data);

    /** @brief 返回当前 Runtime 的稳定 Plugin 描述 */
    const PluginDescriptor& Descriptor() const noexcept;

    void Stop();
    const std::string& InstanceId() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H

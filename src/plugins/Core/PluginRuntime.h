/**
 * @file PluginRuntime.h
 * @brief Plugin 进程有界异步计算运行时
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H
#define DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H

#include <chrono>
#include <cstddef>
#include <memory>
#include <string>
#include <string_view>

#include "common/Execution/ExecutionContract.h"
#include "PluginExecutor.h"
#include "PluginShutdown.h"

namespace dcp::plugin {

/** @brief 归一化后的执行限制；maxRunning 必须为正，maxQueued 为 0 表示不排队 */
struct PluginExecutionLimits
{
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};

enum class PluginRuntimeState
{
    kRunning,
    kFaulted,
    kStopping,
    kStopped,
};

struct PluginRuntimeOptions : PluginExecutionLimits
{
    std::string instanceId;
    /// 0 表示禁用执行看门狗；执行仍由持有共享所有权的线程管理。
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};
    std::shared_ptr<PluginShutdown> shutdown = std::make_shared<PluginShutdown>();
};

/** @brief 拥有排队输入、实际执行和完成责任；超时回包不释放真实执行槽 */
class PluginRuntime final
{
public:
    PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options);
    ~PluginRuntime();

    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

    /** @brief 接纳或立即拒绝计算，不等待执行槽及算法结果 */
    void CalculateAsync(std::string payloadJson, execution_contract::ExecutionDone done);
    const PluginIdentity& Identity() const noexcept;
    void RequestStop();
    bool WaitStopped();
    void Stop();
    PluginRuntimeState State() const;
    const std::string& InstanceId() const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H

/**
 * @file PluginRuntime.h
 * @brief Plugin 进程同步计算运行时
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

struct PluginRuntimeOptions
{
    std::string instanceId;
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
    /// 0 表示禁用执行看门狗；执行仍由持有共享所有权的线程管理。
    std::chrono::milliseconds executionTimeout{120000};
    std::chrono::milliseconds shutdownTimeout{5000};
    std::shared_ptr<PluginShutdown> shutdown = std::make_shared<PluginShutdown>();
};

enum class PluginRuntimeState
{
    kRunning,
    kFaulted,
    kStopping,
    kStopped,
};

/** @brief 统一封装同步准入、执行、结果校验与停止等待 */
class PluginRuntime final
{
public:
    PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options);
    ~PluginRuntime();

    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

    execution_contract::ExecutionOutcome Calculate(std::string_view payloadJson);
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

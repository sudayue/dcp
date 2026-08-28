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

#include "PluginExecutor.h"

namespace dcp::plugin {

struct PluginRuntimeOptions
{
    std::string instanceId;
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
    /// 框架侧执行看门狗：超时快速返回失败并放弃执行线程，避免挂死插件永久占满并发槽；
    /// 0 表示禁用看门狗（同步直接执行）
    std::chrono::milliseconds executionTimeout{120000};
};

/** @brief 统一封装同步准入、执行、结果校验与停止等待 */
class PluginRuntime final
{
public:
    PluginRuntime(std::unique_ptr<PluginExecutor> executor, PluginRuntimeOptions options);
    ~PluginRuntime();

    PluginRuntime(const PluginRuntime&) = delete;
    PluginRuntime& operator=(const PluginRuntime&) = delete;

    PluginCalculateResult Calculate(std::string_view data);
    const PluginIdentity& Identity() const noexcept;
    void Stop();
    const std::string& InstanceId() const noexcept;

private:
    struct Impl;
    std::shared_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_CORE_PLUGIN_RUNTIME_H

/**
 * @file PluginService.h
 * @brief Worker Plugin 目录与同步计算业务入口
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_SERVICE_H
#define DCP_WORKER_PLUGIN_PLUGIN_SERVICE_H

#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <string_view>
#include <vector>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <bthread/types.h>

#include "PluginDirectory.h"

namespace dcp {

using PluginExecutionPort =
    std::function<execution_contract::ExecutionOutcome(const worker::PluginTarget&, std::string_view)>;

struct PluginServiceOptions
{
    std::chrono::milliseconds expirySweepInterval{1000};
    std::function<void(const worker::PluginRemoved&)> removedCallback;
    std::function<void()> pluginsChangedCallback;
    std::function<void(const worker::PluginTarget&)> explicitRemovalCallback;
    std::function<void()> stoppingCallback;
};

enum class PluginServiceState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

/** @brief 组合目录与执行端口 并周期清理过期 v2 runtime */
class PluginService
{
public:
    PluginService(PluginServiceOptions options, PluginDirectory& directory, PluginExecutionPort execute);
    ~PluginService();

    PluginService(const PluginService&) = delete;
    PluginService& operator=(const PluginService&) = delete;

    bool Start();
    void Stop();
    RegisterResult ReplaceVerified(const worker::RegisterPluginCommand& command);
    bool Touch(const worker::RuntimeToken& token);
    execution_contract::ExecutionOutcome Calculate(const worker::PluginTarget& target, std::string_view payloadJson);
    std::optional<worker::PluginTarget> Select(const execution_contract::RouteKey& routeKey);
    std::optional<worker::PluginInstance> SelectInstance(const execution_contract::RouteKey& routeKey);
    worker::PluginProjection CaptureProjection();
    std::optional<worker::PluginRemoved> Remove(const worker::RuntimeToken& expected,
                                                worker::PluginRemovalReason reason);
    PluginServiceState GetState() const;
    std::size_t PluginCount();

private:
    static void* ExpiryRoutine(void* argument);
    void RunExpiryLoop();
    void ExpireHeartbeats();
    void HandleRemoval(const worker::PluginRemoved& removed);
    void HandleRemovals(const std::vector<worker::PluginRemoved>& removed);
    void NotifyPluginsChanged();

    PluginServiceOptions m_options;
    PluginDirectory& m_directory;
    PluginExecutionPort m_execute;
    std::atomic<PluginServiceState> m_state{PluginServiceState::kCreated};
    bthread_t m_expiryThread = 0;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_SERVICE_H

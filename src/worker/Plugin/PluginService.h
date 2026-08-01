/**
 * @file PluginService.h
 * @brief Worker Plugin 统一业务入口
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_SERVICE_H
#define DCP_WORKER_PLUGIN_PLUGIN_SERVICE_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <bthread/types.h>

#include "Plugin/PluginClient.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginTypes.h"

namespace dcp {

struct PluginServiceOptions
{
    std::chrono::milliseconds probeInterval{30000};
    std::uint32_t failureThreshold = 2;
    std::int64_t leaseTtlMs = 30000;
    std::vector<std::string> allowedEndpointHosts;
};

enum class PluginServiceState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

/**
 * @brief 组合 Directory/Client 并运行健康探测线程
 */
class PluginService
{
public:
    PluginService(PluginServiceOptions options, PluginDirectory& directory, PluginClient& client);
    ~PluginService();

    PluginService(const PluginService&) = delete;
    PluginService& operator=(const PluginService&) = delete;

    bool Start();
    void Stop();

    RegisterResult Register(const worker::RegisterPluginCommand& command);
    bool Renew(std::string_view instanceId);
    bool Unregister(std::string_view instanceId);

    PluginCalculationResult Calculate(std::string_view routeKey, std::string_view payloadJson);

    PluginStartResult StartExecution(const worker::PluginTarget& target, std::string_view executionId,
                                     std::string_view payloadJson);

    PluginQueryResult GetExecution(const worker::PluginTarget& target, std::string_view executionId);

    std::optional<worker::PluginTarget> Select(std::string_view routeKey);

    worker::PluginProjection CaptureProjection();

    std::optional<worker::PluginRemoved> Evict(std::string_view instanceId, std::string_view endpoint,
                                               worker::PluginRemovalReason reason);

    void SetRemovedCallback(std::function<void(const worker::PluginRemoved&)> callback);
    void SetAlgorithmsChangedCallback(std::function<void()> callback);

    PluginServiceState GetState() const;
    std::size_t PluginCount() const;
    std::optional<std::string> FindRouteKeyByFunction(std::string_view function) const;
    std::optional<std::string> ResolveModelRouteKey(std::int64_t pluginId) const;

private:
    static void* HealthRoutine(void* arg);
    void RunHealthLoop();
    void ProbeOnce();
    void ProbeTarget(const worker::PluginLeaseToken& token);
    void HandleRemoval(const worker::PluginRemoved& removed);
    void NotifyAlgorithmsChanged();

    PluginServiceOptions m_options;
    PluginDirectory& m_directory;
    PluginClient& m_client;

    std::atomic<PluginServiceState> m_state{PluginServiceState::kCreated};
    bthread_t m_healthThread = 0;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;

    bthread::Mutex m_callbackMutex;
    std::function<void(const worker::PluginRemoved&)> m_removedCallback;
    std::function<void()> m_algorithmsChangedCallback;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_SERVICE_H

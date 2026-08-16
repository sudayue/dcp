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
    std::chrono::milliseconds leaseCleanupInterval{1000};
    std::vector<std::string> allowedEndpointHosts;
    /// 插件实例被移除时在锁外调用；构造期固定且异常隔离，不得运行期替换
    std::function<void(const worker::PluginRemoved&)> removedCallback;
    /// 算法集合发生变化时在锁外调用；构造期固定且异常隔离，不得运行期替换
    std::function<void()> algorithmsChangedCallback;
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
    RegisterResult ReplaceVerified(const worker::RegisterPluginCommand& command);
    bool Touch(const worker::RuntimeToken& token);
    bool Renew(std::string_view instanceId);
    bool Unregister(std::string_view instanceId);

    PluginCalculationResult Calculate(const worker::PluginTarget& target, std::string_view payloadJson);

    PluginStartResult StartExecution(const worker::PluginTarget& target, std::string_view executionId,
                                     std::string_view payloadJson);

    PluginQueryResult GetExecution(const worker::PluginTarget& target, std::string_view executionId);

    std::optional<worker::PluginTarget> Select(std::string_view routeKey);
    std::optional<worker::PluginInstance> SelectInstance(std::string_view routeKey);

    worker::PluginProjection CaptureProjection();

    std::optional<worker::PluginRemoved> Evict(const worker::RuntimeToken& expected,
                                               worker::PluginRemovalReason reason);

    PluginServiceState GetState() const;
    std::size_t PluginCount();

private:
    static void* HealthRoutine(void* arg);
    void RunHealthLoop();
    void ExpireLeases();
    void ProbeOnce();
    void ProbeTarget(const worker::RuntimeToken& token);
    void HandleRemoval(const worker::PluginRemoved& removed);
    void HandleRemovals(const std::vector<worker::PluginRemoved>& removed);
    void NotifyAlgorithmsChanged();

    PluginServiceOptions m_options;
    PluginDirectory& m_directory;
    PluginClient& m_client;

    std::atomic<PluginServiceState> m_state{PluginServiceState::kCreated};
    bthread_t m_healthThread = 0;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_SERVICE_H

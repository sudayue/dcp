/**
 * @file PluginDirectory.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H
#define DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <bthread/mutex.h>

#include "Plugin/PluginTypes.h"

namespace dcp {

enum class RegisterStatus
{
    kRegistered,
    kIdempotent,
    kConflict,
    kInvalid,
};

struct RegisterResult
{
    RegisterStatus status = RegisterStatus::kInvalid;
    std::string message;
    worker::PluginInstance instance;

    bool IsSuccess() const;
    bool IsChanged() const;
};

struct PluginDirectoryOptions
{
    std::chrono::milliseconds defaultLeaseTtl{30000};
    std::function<worker::TimePoint()> clockNow;
};

/**
 * @brief Worker Plugin 实例状态表与索引
 */
class PluginDirectory
{
public:
    explicit PluginDirectory(PluginDirectoryOptions options = {});

    RegisterResult Register(const worker::RegisterPluginCommand& command);
    bool Renew(std::string_view instanceId);
    std::optional<worker::PluginRemoved> Unregister(std::string_view instanceId,
                                                    worker::PluginRemovalReason reason);

    std::optional<worker::PluginRemoved> Evict(const worker::PluginLeaseToken& expected,
                                               worker::PluginRemovalReason reason);

    bool RecordHealthSuccess(const worker::PluginLeaseToken& expected);
    std::optional<worker::PluginRemoved> RecordHealthFailure(const worker::PluginLeaseToken& expected,
                                                             std::uint32_t threshold);

    std::optional<worker::PluginTarget> Select(std::string_view routeKey);
    std::optional<worker::PluginInstance> Find(std::string_view instanceId) const;

    std::vector<worker::PluginLeaseToken> HealthTargets() const;
    worker::PluginProjection Capture();
    std::vector<worker::PluginRemoved> Clear(worker::PluginRemovalReason reason);

    std::optional<std::string> FindRouteKeyByFunction(std::string_view function) const;
    std::optional<std::string> ResolveModelRouteKey(std::int64_t pluginId) const;
    std::size_t Count() const;

    static std::string BuildRouteKey(const worker::PluginDescriptor& descriptor);

private:
    worker::TimePoint Now() const;
    void RemoveExpiredLocked(worker::TimePoint now);
    void AddInstanceLocked(const worker::PluginInstance& instance);
    void RemoveInstanceLocked(const std::string& instanceId);
    bool MatchesToken(const worker::PluginInstance& instance, const worker::PluginLeaseToken& token) const;
    bool HasDescriptorConflict(const std::string& routeKey, const worker::PluginDescriptor& descriptor) const;
    bool IsSameCommand(const worker::PluginInstance& instance,
                       const worker::RegisterPluginCommand& command) const;

    PluginDirectoryOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, worker::PluginInstance> m_instances;
    std::unordered_map<std::string, std::string> m_endpointToInstance;
    std::unordered_map<std::string, std::vector<std::string>> m_routeToInstances;
    std::unordered_map<std::string, std::size_t> m_routeCursor;
    std::unordered_map<std::string, std::string> m_funcToRoute;
    std::unordered_map<std::int64_t, std::string> m_pluginIdToRoute;
    std::uint64_t m_generation = 0;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H

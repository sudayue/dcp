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
#include <utility>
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
    RegisterResult() = default;
    RegisterResult(RegisterStatus resultStatus, std::string resultMessage, worker::PluginInstance resultInstance,
                   std::optional<worker::PluginRemoved> replacedInstance = std::nullopt)
        : status(resultStatus),
          message(std::move(resultMessage)),
          instance(std::move(resultInstance)),
          replaced(std::move(replacedInstance))
    {
    }

    RegisterStatus status = RegisterStatus::kInvalid;
    std::string message;
    worker::PluginInstance instance;
    std::optional<worker::PluginRemoved> replaced;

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

    RegisterResult ReplaceVerified(const worker::RegisterPluginCommand& command);
    RegisterResult Register(const worker::RegisterPluginCommand& command);
    bool Touch(const worker::RuntimeToken& expected);
    bool Renew(std::string_view instanceId);
    std::optional<worker::PluginRemoved> Unregister(std::string_view instanceId, worker::PluginRemovalReason reason);

    std::optional<worker::PluginRemoved> Remove(const worker::RuntimeToken& expected,
                                                worker::PluginRemovalReason reason);
    std::optional<worker::PluginRemoved> Evict(const worker::RuntimeToken& expected,
                                               worker::PluginRemovalReason reason);

    bool RecordHealthSuccess(const worker::RuntimeToken& expected);
    std::optional<worker::PluginRemoved> RecordHealthFailure(const worker::RuntimeToken& expected,
                                                             std::uint32_t threshold);

    std::optional<worker::PluginTarget> Select(std::string_view routeKey);
    std::optional<worker::PluginInstance> SelectInstance(std::string_view routeKey);
    std::optional<worker::PluginInstance> Find(std::string_view instanceId) const;

    std::vector<worker::RuntimeToken> HealthTargets() const;
    std::vector<worker::PluginRemoved> Expire();
    std::vector<worker::PluginRemoved> Expire(worker::TimePoint now);
    worker::PluginProjection Capture() const;
    std::vector<worker::PluginRemoved> Clear(worker::PluginRemovalReason reason);

    std::size_t Count() const;

    static std::string BuildRouteKey(const worker::PluginDescriptor& descriptor);

private:
    worker::TimePoint Now() const;
    void AddInstanceLocked(const worker::PluginInstance& instance);
    void RemoveInstanceLocked(const std::string& instanceId);
    bool MatchesToken(const worker::PluginInstance& instance, const worker::RuntimeToken& token) const;
    bool HasDescriptorConflict(const worker::PluginDescriptor& descriptor) const;
    bool IsSameCommand(const worker::PluginInstance& instance, const worker::RegisterPluginCommand& command) const;
    void MergeCommandLocked(worker::PluginInstance& instance, const worker::RegisterPluginCommand& command);

    PluginDirectoryOptions m_options;
    mutable bthread::Mutex m_mutex;
    std::unordered_map<std::string, worker::PluginInstance> m_instances;
    std::unordered_map<std::string, std::string> m_endpointToInstance;
    std::unordered_map<std::string, PluginKey> m_endpointOwners;
    std::unordered_map<std::string, std::vector<std::string>> m_routeToInstances;
    std::unordered_map<std::string, std::size_t> m_routeCursor;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H

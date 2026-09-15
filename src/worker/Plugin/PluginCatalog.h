/**
 * @file PluginCatalog.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_CATALOG_H
#define DCP_WORKER_PLUGIN_PLUGIN_CATALOG_H

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "common/Execution/ExecutionContract.h"

#include "PluginTypes.h"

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

struct PluginCatalogOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
};

/**
 * @brief Worker Plugin 实例状态表与索引
 */
class PluginCatalog
{
public:
    explicit PluginCatalog(PluginCatalogOptions options = {});

    RegisterResult ReplaceVerified(const worker::RegisterPluginCommand& command, worker::TimePoint now);
    bool Touch(const worker::RuntimeToken& expected, worker::TimePoint now);

    std::optional<worker::PluginRemoved> Remove(const worker::RuntimeToken& expected,
                                                worker::PluginRemovalReason reason);

    std::optional<worker::PluginTarget> Select(const execution_contract::RouteKey& routeKey, worker::TimePoint now);
    std::optional<worker::PluginInstance> SelectInstance(const execution_contract::RouteKey& routeKey,
                                                         worker::TimePoint now);
    std::optional<worker::PluginInstance> Find(std::string_view instanceId, worker::TimePoint now) const;

    std::vector<worker::PluginRemoved> Expire(worker::TimePoint now);
    worker::PluginProjection Capture(worker::TimePoint now) const;
    std::vector<worker::PluginRemoved> Clear(worker::PluginRemovalReason reason);

    std::size_t Count(worker::TimePoint now) const;

    static std::string BuildRouteKey(const worker::PluginInfo& identity);

private:
    struct PluginRouteBucket
    {
        std::vector<std::string> instanceIds;
        std::size_t roundRobinCursor = 0;
    };

    void AddRouteMember(const execution_contract::RouteKey& routeKey, const std::string& instanceId);
    void RemoveRouteMember(const worker::PluginInstance& instance);
    void RemoveInstance(const std::string& instanceId);
    bool MatchesToken(const worker::PluginInstance& instance, const worker::RuntimeToken& token) const;
    bool HasIdentityConflict(const worker::PluginInfo& identity, worker::TimePoint now) const;
    bool IsSameCommand(const worker::PluginInstance& instance, const worker::RegisterPluginCommand& command) const;

    PluginCatalogOptions m_options;
    std::unordered_map<std::string, worker::PluginInstance> m_instances;
    std::map<execution_contract::RouteKey, PluginRouteBucket> m_pluginsByRoute;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_CATALOG_H

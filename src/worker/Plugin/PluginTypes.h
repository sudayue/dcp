/**
 * @file PluginTypes.h
 * @brief Worker 进程内插件管理类型
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_TYPES_H
#define DCP_WORKER_PLUGIN_PLUGIN_TYPES_H

#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace dcp::worker {

using TimePoint = std::chrono::steady_clock::time_point;

enum class PluginKind
{
    kModel,
    kHost,
};

struct PluginDescriptor
{
    std::int64_t pluginId = 0;
    PluginKind kind = PluginKind::kModel;
    std::string contractDigest;
    std::string modelInfoJson;
    std::vector<std::string> capabilities;
};

struct RegisterPluginCommand
{
    PluginDescriptor descriptor;
    std::string instanceId;
    std::string rpcEndpoint;
    std::int64_t processId = 0;
    std::uint32_t protocolVersion = 0;
};

struct PluginInstance
{
    PluginDescriptor descriptor;
    std::string instanceId;
    std::string rpcEndpoint;
    std::int64_t processId = 0;
    std::uint32_t protocolVersion = 0;
    TimePoint leaseDeadline;
    std::uint32_t healthFailures = 0;
};

struct PluginTarget
{
    std::string instanceId;
    std::string rpcEndpoint;
};

struct PluginLeaseToken
{
    std::string instanceId;
    std::string rpcEndpoint;
    TimePoint leaseDeadline;
};

enum class PluginRemovalReason
{
    kExplicitUnregister,
    kLeaseExpired,
    kHealthCheckFailed,
    kExecutionQueryFailed,
    kWorkerStopping,
};

struct PluginRemoved
{
    PluginInstance instance;
    PluginRemovalReason reason;
};

struct PluginProjection
{
    std::uint64_t generation = 0;
    std::vector<PluginInstance> plugins;
};

}  // namespace dcp::worker

#endif  // DCP_WORKER_PLUGIN_PLUGIN_TYPES_H

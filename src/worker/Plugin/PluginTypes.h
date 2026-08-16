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

#include "common/Plugin/PluginIdentity.h"

namespace dcp::worker {

using TimePoint = std::chrono::steady_clock::time_point;
using PluginKind = PluginType;
using PluginInfo = dcp::PluginInfo;

struct RegisterPluginCommand
{
    PluginInfo identity;
    std::string sessionId;
    std::string rpcEndpoint;
};

struct PluginInstance
{
    PluginInfo identity;
    std::string sessionId;
    std::string rpcEndpoint;
    TimePoint heartbeatDeadline;
};

struct PluginTarget
{
    std::string sessionId;
    std::string rpcEndpoint;
};

struct RuntimeToken
{
    std::string rpcEndpoint;
    std::string sessionId;
};

enum class PluginRemovalReason
{
    kHeartbeatTimeout,
    kCalculateTransportFailed,
    kRuntimeReplaced,
    kWorkerStopping,
};

struct PluginRemoved
{
    PluginInstance instance;
    PluginRemovalReason reason;
};

struct PluginProjection
{
    std::vector<PluginInstance> plugins;
};

}  // namespace dcp::worker

#endif  // DCP_WORKER_PLUGIN_PLUGIN_TYPES_H

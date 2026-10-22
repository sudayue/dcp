/**
 * @file PluginTypes.h
 * @brief Worker 进程内插件管理类型
 */

#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_TYPES_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_TYPES_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "contracts/PluginRegistration.h"

namespace dcp::node_execution {

using TimePoint = std::chrono::steady_clock::time_point;

struct PluginInstance
{
    std::string instanceId;
    std::string rpcEndpoint;
    TimePoint heartbeatDeadline;
    PluginAdvertisement advertisement{};
    std::string instanceName{};
    std::size_t activeInvocations = 0;
    std::uint32_t processId = 0;
    std::uint64_t processStartTicks = 0;
};

struct PluginTarget
{
    std::string instanceId;
    std::string rpcEndpoint;
    PluginRelease release{};
    EnabledOperation operation{};
};

struct RuntimeToken
{
    std::string rpcEndpoint;
    std::string instanceId;
};

enum class PluginRemovalReason
{
    kHeartbeatTimeout,
    kCalculateTransportFailed,
    kCalculateInstanceMismatch,
    kRuntimeReplaced,
    kWorkerStopping,
};

struct PluginRemoved
{
    /// 已撤销实例的准确身份；通知不拥有完整广告。
    RuntimeToken instance;
    PluginRemovalReason reason;
};

struct PluginProjection
{
    std::vector<PluginInstance> plugins;
};

}  // namespace dcp::node_execution

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_TYPES_H

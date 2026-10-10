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

#include "contracts/PluginContract.h"
#include "platform/node/PluginPublication.h"

namespace dcp {
struct PluginProbeResult
{
    bool transportSucceeded = false;
    std::string instanceId;
    std::string message;
    PluginPublication descriptor{};
    std::string instanceName{};
    std::optional<PluginCapabilities> policy = std::nullopt;
};

}  // namespace dcp

namespace dcp::node_execution {

using TimePoint = std::chrono::steady_clock::time_point;

struct RegisterPluginCommand
{
    std::string instanceId;
    std::string rpcEndpoint;
    PluginPublication descriptor{};
    std::string instanceName{};
    /// 登记必须携带明确实例能力；缺失时拒绝，不隐式启用完整定义。
    std::optional<PluginCapabilities> policy = std::nullopt;
};

struct PluginInstance
{
    std::string instanceId;
    std::string rpcEndpoint;
    TimePoint heartbeatDeadline;
    PluginPublication descriptor{};
    std::string instanceName{};
    std::size_t activeInvocations = 0;
    PluginCapabilities policy;
};

struct PluginTarget
{
    std::string instanceId;
    std::string rpcEndpoint;
    PluginPublication descriptor{};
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
    PluginInstance instance;
    PluginRemovalReason reason;
};

struct PluginProjection
{
    std::vector<PluginInstance> plugins;
};

}  // namespace dcp::node_execution

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_TYPES_H

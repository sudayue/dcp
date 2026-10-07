/**
 * @file PluginTypes.h
 * @brief Worker 进程内插件管理类型
 */

#ifndef DCP_PLATFORM_CORE_EXECUTION_PLUGIN_TYPES_H
#define DCP_PLATFORM_CORE_EXECUTION_PLUGIN_TYPES_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "common/Plugin/PluginDescriptor.h"

namespace dcp {
struct PluginProbeResult
{
    bool transportSucceeded = false;
    std::string instanceId;
    std::string message;
    PluginDescriptor descriptor{};
    std::string instanceName{};
    std::optional<PluginInstancePolicy> policy = std::nullopt;
};

}  // namespace dcp

namespace dcp::worker {

using TimePoint = std::chrono::steady_clock::time_point;

struct RegisterPluginCommand
{
    std::string instanceId;
    std::string rpcEndpoint;
    PluginDescriptor descriptor{};
    std::string instanceName{};
    /// 缺失为完整定义；正式 RPC 总是交付明确实例策略。
    std::optional<PluginInstancePolicy> policy = std::nullopt;
};

struct PluginInstance
{
    std::string instanceId;
    std::string rpcEndpoint;
    TimePoint heartbeatDeadline;
    PluginDescriptor descriptor{};
    std::string instanceName{};
    std::size_t activeInvocations = 0;
    PluginInstancePolicy policy;
};

struct PluginTarget
{
    std::string instanceId;
    std::string rpcEndpoint;
    PluginDescriptor descriptor{};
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

}  // namespace dcp::worker

#endif  // DCP_PLATFORM_CORE_EXECUTION_PLUGIN_TYPES_H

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
    std::string registrationSessionId{};
};

struct PluginTarget
{
    std::string instanceId;
    std::string rpcEndpoint;
    PluginRelease release{};
    EnabledOperation operation{};
    std::string registrationSessionId{};
};

struct RuntimeToken
{
    std::string rpcEndpoint;
    std::string instanceId;
};

/** @brief 一次登记握手的客户端尝试；重试不能更换进程或端点。 */
struct PluginRegistrationAttempt
{
    std::string instanceId;
    std::string rpcEndpoint;
    std::string attemptId;
};

/** @brief 只有当前登记会话能续租或撤销登记；不用于执行信用结算。 */
struct PluginRegistrationToken
{
    std::string rpcEndpoint;
    std::string instanceId;
    std::string sessionId;
};

struct BeginRegistrationResult
{
    bool success = false;
    std::string message;
    std::string sessionId;
};

enum class PluginRemovalReason
{
    kHeartbeatTimeout,
    kCalculateTransportFailed,
    kCalculateInstanceMismatch,
    kRuntimeReplaced,
    kWorkerStopping,
    kUnregistered,
    kProcessExited,
};

struct PluginRemoved
{
    /// 已撤销实例的准确身份；通知不拥有完整广告。
    PluginRegistrationToken instance;
    PluginRemovalReason reason;
};

/** @brief 注销结果：未找到为 false/null；取消待提交为 true/null；撤销活动登记为 true/移除事件。 */
struct RegistrationCloseResult
{
    bool closed = false;
    std::optional<PluginRemoved> removed;
};

struct PluginProjection
{
    std::vector<PluginInstance> plugins;
};

}  // namespace dcp::node_execution

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_TYPES_H

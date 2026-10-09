/**
 * @file NodeTypes.h
 * @brief Master 进程内 Worker 会话与调度目标类型（无 Proto 依赖）
 */

#ifndef DCP_PLATFORM_NODE_NODE_TYPES_H
#define DCP_PLATFORM_NODE_NODE_TYPES_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

#include "contracts/PluginDescriptor.h"

namespace dcp {

/** @brief Worker Probe 归一化结果 */
struct NodeProbeResult
{
    bool succeeded = false;
    std::string instanceId;
    std::uint32_t capacity = 0;
    std::string message;
};

/** @brief 由 endpoint 和不可复用 instanceId 共同标识的 Worker 会话 */
struct NodeSessionIdentity
{
    std::string endpoint;
    std::string instanceId;

    bool operator==(const NodeSessionIdentity& other) const
    {
        return endpoint == other.endpoint && instanceId == other.instanceId;
    }

    bool operator!=(const NodeSessionIdentity& other) const { return !(*this == other); }
};

/** @brief NodeSessionIdentity 哈希函数 */
struct NodeSessionIdentityHash
{
    std::size_t operator()(const NodeSessionIdentity& session) const noexcept
    {
        const auto endpointHash = std::hash<std::string>{}(session.endpoint);
        const auto instanceIdHash = std::hash<std::string>{}(session.instanceId);
        return endpointHash ^ (instanceIdHash << 1U);
    }
};

using NodeSessionIdentitySet = std::unordered_set<NodeSessionIdentity, NodeSessionIdentityHash>;

/** @brief 一次 Worker 调用的固定目标 */
struct NodeDispatchTarget
{
    std::string endpoint;
    std::string nodeInstanceId;
    PluginDescriptor descriptor{};
    std::string pluginInstanceId{};
    std::string pluginEndpoint{};
};

/** @brief 精确发布的调度预留失败原因。 */
enum class ReserveFailure
{
    kNotFound,
    kUnavailable,
};

/** @brief Worker 登记结果，实例替换时返回旧会话 */
struct NodeRegisterResult
{
    bool accepted = false;
    std::optional<NodeSessionIdentity> replacedSession;
};

/** @brief Worker v3 控制面提交的完整发布描述及独立容量配置。 */
struct NodePluginReport
{
    NodeSessionIdentity session;
    std::vector<PluginInstanceAdvertisement> instances{};
    std::uint64_t reportSequence = 0;
};

struct NodeSnapshot
{
    NodeSessionIdentity session;
    std::uint64_t sequence = 0;
    std::vector<PluginInstanceAdvertisement> instances{};
    bool online = false;
};
/** @brief 单个精确执行合同的容量准入结果。 */
struct NodeAdmission
{
    bool knownRelease = false;
    std::optional<PayloadSchema> outputSchema;
    std::optional<PluginOperation> operation{};
};

/** @brief 完整逻辑 Plugin 集合应用结果 */
struct NodePluginReportResult
{
    bool accepted = false;
    std::string message;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_TYPES_H

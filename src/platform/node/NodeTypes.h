/**
 * @file NodeTypes.h
 * @brief Master 进程内 Worker 会话与调度目标类型（无 Proto 依赖）
 */

#ifndef DCP_PLATFORM_NODE_NODE_TYPES_H
#define DCP_PLATFORM_NODE_NODE_TYPES_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <variant>
#include <vector>

#include "contracts/PluginRegistration.h"

namespace dcp {

using NodeServiceTimePoint = std::chrono::steady_clock::time_point;

/** @brief 控制端在根准备时冻结最高在线发布；整树共享，不属于插件公共合同。 */
using PluginReleaseSnapshot = std::map<std::string, PluginRelease>;
/** @brief 根接纳的发布、输入及期望输出编码；未指定时使用所选操作默认输出。 */
struct RootSelectionInput
{
    std::string pluginId;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    std::size_t inputSize = 0;
    std::size_t maxResultSize = 0;
    PayloadEncoding requestedOutputEncoding = PayloadEncoding::kUnspecified;
};
/** @brief 同一次目录读取准备的根选择；不持有槽位或执行权。 */
struct RootSelection
{
    std::shared_ptr<const PluginReleaseSnapshot> releases;
    PluginSelection selection;
    PluginOperation operation;
    std::size_t maxResultSize = 0;
    PayloadEncoding selectedOutputEncoding = PayloadEncoding::kUnspecified;
};
enum class RootSelectionFailure
{
    kReleaseNotFound,
    kNoDefaultOperation,
    kCapacityUnsupported,
    kEncodingMismatch,
    kOutputNotAcceptable,
};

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

    bool operator==(const NodeSessionIdentity& other) const noexcept(false) = default;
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

/** @brief 对外发现投影；operations 仅包含在线启用操作，不冒充完整发布合同。 */
struct AvailablePluginPublication
{
    PluginRelease release;
    std::string displayName;
    std::vector<PluginOperation> operations;
    PluginPublishedLimits publishedLimits;
};

enum class PluginDiscoveryFailure
{
    kCapacity
};
using PluginDiscoveryResult = std::variant<std::vector<AvailablePluginPublication>, PluginDiscoveryFailure>;

/** @brief 一次 Worker 调用的固定目标 */
struct NodeDispatchTarget
{
    std::string endpoint;
    std::string nodeInstanceId;
    PluginRelease release{};
    EnabledOperation operation{};
    std::string pluginInstanceId{};
};

/** @brief 精确发布的调度预留失败原因。 */
enum class ReserveFailure
{
    kNotFound,
    kUnavailable,  ///< 暂时不可用；不表示远端实际业务已经退出。
    kCapacity,     ///< 会话等硬接纳额度已满，子任务不可盲等。
};

/** @brief Worker 登记结果，实例替换时返回旧会话 */
struct NodeRegisterResult
{
    bool accepted = false;
    std::optional<NodeSessionIdentity> replacedSession;
};

using NodePluginSnapshot = std::shared_ptr<const std::vector<PluginInstanceAdvertisement>>;

/** @brief 远端分块接收组装的完整报告，提交时移交实例列表。 */
struct NodePluginReport
{
    NodeSessionIdentity session;
    std::vector<PluginInstanceAdvertisement> instances{};
    std::uint64_t reportSequence = 0;
};

struct NodeSessionOptions
{
    NodeSessionIdentity session;
    std::uint32_t capacity = 4;
    std::chrono::milliseconds heartbeatInterval{5000};
};

/** @brief 本地直接调用与远端 RPC 各自适配；失败或异常不证明执行退出。
 * 会话串行调用端口，初次登记成功后才心跳或报告；失租后再次登记，不重放业务。
 * 端口可阻塞并抛异常，由会话边界隔离；不能从端口内同步等待本会话停止。
 */
struct NodeSessionPorts
{
    std::function<std::optional<std::string>(const NodeSessionIdentity&, std::uint32_t)> registerNode;
    std::function<bool(const NodeSessionIdentity&)> heartbeat;
    /// 实例快照不能为空指针；空列表表示撤回全部广告。
    std::function<bool(const NodeSessionIdentity&, std::uint64_t, NodePluginSnapshot)> report;
};

struct NodeSnapshot
{
    NodeSnapshot() = default;
    NodeSnapshot(
        NodeSessionIdentity identity, std::uint64_t projectionSequence,
        std::vector<PluginInstanceAdvertisement> instances, bool isOnline
    )
        : session(std::move(identity))
        , sequence(projectionSequence)
        , instanceSnapshot(std::make_shared<const std::vector<PluginInstanceAdvertisement>>(std::move(instances)))
        , online(isOnline)
    {
    }
    /** @brief 不可变报告的只读共享视图；快照持有来源正文至消费者退出，不复制大广告。 */
    const std::vector<PluginInstanceAdvertisement>& Instances() const
    {
        static const std::vector<PluginInstanceAdvertisement> empty;
        return instanceSnapshot ? *instanceSnapshot : empty;
    }
    /** @brief 比较节点身份、报告序号、在线状态和完整广告值，不比较共享存储地址。 */
    bool operator==(const NodeSnapshot& other) const
    {
        return session == other.session && sequence == other.sequence && online == other.online &&
               Instances() == other.Instances();
    }
    NodeSessionIdentity session;
    std::uint64_t sequence = 0;
    NodePluginSnapshot instanceSnapshot;
    bool online = false;
};
/** @brief 精确合同查询失败；操作未启用与输入容量不支持分别表达，不表示当前执行槽位已满。 */
enum class NodeAdmissionFailure
{
    kContractNotFound,
    kCapacityUnsupported,
    kOperationDisabled,
};

/** @brief 成功返回单个实例容量配置支持的完整操作合同；查询不预留执行槽位。 */
using NodeAdmission = std::variant<NodeAdmissionFailure, PluginOperation>;

/** @brief 完整逻辑 Plugin 集合应用结果 */
struct NodePluginReportResult
{
    bool accepted = false;
    std::string message;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_NODE_NODE_TYPES_H

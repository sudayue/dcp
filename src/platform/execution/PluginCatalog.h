/**
 * @file PluginCatalog.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_CATALOG_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_CATALOG_H

#include <chrono>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "PluginTypes.h"
#include "contracts/PluginRegistration.h"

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
    RegisterResult(
        RegisterStatus resultStatus, std::string resultMessage, node_execution::PluginRegistrationToken resultInstance,
        std::optional<node_execution::PluginRemoved> replacedInstance = std::nullopt
    )
        : status(resultStatus)
        , message(std::move(resultMessage))
        , instance(std::move(resultInstance))
        , replaced(std::move(replacedInstance))
    {
    }

    RegisterStatus status = RegisterStatus::kInvalid;
    std::string message;
    /// 登记结果只携带准确身份；完整广告由目录或拥有预算的快照提供。
    node_execution::PluginRegistrationToken instance;
    /// 本次首次撤销的旧实例；旧身份已由 Remove/Expire/Clear 撤销时不重复通知。
    std::optional<node_execution::PluginRemoved> replaced;

    bool IsSuccess() const;
    bool IsChanged() const;
};

struct PluginCatalogOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
    std::size_t maxInputSize = std::numeric_limits<std::size_t>::max();
};

/**
 * @brief Worker Plugin 实例状态表与索引
 */
class PluginCatalog
{
public:
    /// 上限只约束当前有效登记与未完成握手，删除后立即归还容量。
    static constexpr std::size_t kMaxEndpointIdentities = 4096;
    static constexpr std::size_t kMaxPendingRegistrations = 4096;
    static constexpr std::chrono::seconds kRegistrationTimeout{10};
    explicit PluginCatalog(PluginCatalogOptions options = {});

    /** @brief 创建受期限和容量限制的待提交会话；相同尝试幂等返回原票据且不延长期限。 */
    node_execution::BeginRegistrationResult BeginRegistration(
        node_execution::PluginRegistrationAttempt attempt, std::string newSessionId, node_execution::TimePoint now
    );
    /** @brief 只接受有效票据；活跃重复提交须声明完全一致且不续租、不重置执行信用。 */
    RegisterResult RegisterPlugin(
        std::string_view sessionId, PluginInstanceAdvertisement command, node_execution::TimePoint now
    );
    bool Touch(const node_execution::PluginRegistrationToken& expected, node_execution::TimePoint now);
    bool CancelRegistration(const node_execution::PluginRegistrationToken& expected);
    /** @brief 外围预算账本仅查询当前待提交身份，不取得完整广告。 */
    bool HasPendingRegistration(const std::string& sessionId) const;
    bool ContainsRegistration(const node_execution::PluginRegistrationToken& token, node_execution::TimePoint now)
        const;
    void ExpirePending(node_execution::TimePoint now);
    std::string PendingSession(const node_execution::PluginRegistrationAttempt& attempt, node_execution::TimePoint now)
        const;
    std::optional<node_execution::PluginRemoved> Remove(
        const node_execution::PluginRegistrationToken& expected, node_execution::PluginRemovalReason reason
    );

    /** @brief 按精确发布、合同与字节预算原子预留活实例；完成尾部须 Release。 */
    std::optional<node_execution::PluginTarget> Reserve(
        const PluginSelection& selection, std::size_t inputSize, node_execution::TimePoint now,
        std::string_view expectedInstanceId = {}
    );
    /** @brief 准确实例完成后归还原代次信用；旧代次释放不能改变新实例容量。 */
    void Release(const node_execution::PluginTarget& target) noexcept;
    /** @brief 不复制描述地核对完整实例令牌及实时租约。 */
    bool Contains(const node_execution::RuntimeToken& token, node_execution::TimePoint now) const;
    std::optional<node_execution::PluginInstance> Find(std::string_view instanceId, node_execution::TimePoint now)
        const;

    /** @brief 当前在线广告快照的值内存估算；溢出返回 size_t 最大值。 */
    std::size_t AdvertisementSnapshotBytes(node_execution::TimePoint now) const;

    std::vector<node_execution::PluginRemoved> Expire(node_execution::TimePoint now);
    node_execution::PluginProjection Capture(node_execution::TimePoint now) const;
    /** @brief 只复制当前在线广告，不复制活动计数/期限或生成第二份中间投影。 */
    std::vector<PluginInstanceAdvertisement> CaptureAdvertisements(node_execution::TimePoint now) const;
    /** @brief 删除全部登记和待提交会话；尚未归还的执行信用只保留到最后一次 Release。 */
    std::vector<node_execution::PluginRemoved> Clear(node_execution::PluginRemovalReason reason);

    std::size_t Count(node_execution::TimePoint now) const;

private:
    struct InstanceRecord
    {
        node_execution::PluginInstance instance;
    };
    struct PendingRegistration
    {
        node_execution::PluginRegistrationAttempt attempt;
        node_execution::TimePoint deadline;
    };
    struct RetiredInvocations
    {
        std::string rpcEndpoint;
        std::size_t active = 0;
    };
    struct PluginRouteBucket
    {
        std::vector<std::string> instanceIds;
        std::size_t roundRobinCursor = 0;
    };

    void RemoveRouteMember(const node_execution::PluginInstance& instance);
    RegisterResult CommitRegistration(
        node_execution::PluginInstance instance, std::optional<std::string> replacedInstanceId
    );
    void RemoveInstances(const std::vector<node_execution::PluginRemoved>& removed);
    bool MatchesToken(const node_execution::PluginInstance& instance, const node_execution::RuntimeToken& token) const;

    PluginCatalogOptions m_options;
    /// 只保存当前登记；失效广告不进入历史身份墓碑。
    std::unordered_map<std::string, InstanceRecord> m_instances;
    std::unordered_map<std::string, PendingRegistration> m_pendingRegistrations;
    /// 不含广告，只在尚有真实未退出的调用时保留。
    std::unordered_map<std::string, RetiredInvocations> m_retiredInstances;
    std::map<std::pair<std::string, std::string>, PluginRouteBucket> m_pluginsByRelease;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_CATALOG_H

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
#include <unordered_set>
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
        RegisterStatus resultStatus, std::string resultMessage, node_execution::RuntimeToken resultInstance,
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
    node_execution::RuntimeToken instance;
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
    /// 当前端点身份及已被替换 UUID 各自的硬上限；满时明确拒绝新增/替换，不驱逐隔离记录。
    static constexpr std::size_t kMaxEndpointIdentities = 4096;
    static constexpr std::size_t kMaxReplacedIdentities = 4096;
    explicit PluginCatalog(PluginCatalogOptions options = {});

    /** @brief 校验完整冻结登记后提交实例及路由；拒绝或准备失败保留原目录和在途信用。
     * 同 UUID 失租/撤销恢复须重查在线冲突，恢复可见性返回 kRegistered；活跃重登为 kIdempotent。
     * 同端点新 UUID 接管后旧 UUID 永远不能在本目录代次重新登记，包括旧信用已归还的情况。
     */
    RegisterResult RegisterPlugin(PluginInstanceAdvertisement command, node_execution::TimePoint now);
    bool Touch(const node_execution::RuntimeToken& expected, node_execution::TimePoint now);

    std::optional<node_execution::PluginRemoved> Remove(
        const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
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

    /** @brief 不复制广告地读取准确在线实例的冻结活动上限。 */
    std::optional<std::size_t> ActivityLimit(const node_execution::RuntimeToken& token, node_execution::TimePoint now)
        const;
    /** @brief 当前在线广告快照的值内存估算；溢出返回 size_t 最大值。 */
    std::size_t AdvertisementSnapshotBytes(node_execution::TimePoint now) const;

    std::vector<node_execution::PluginRemoved> Expire(node_execution::TimePoint now);
    node_execution::PluginProjection Capture(node_execution::TimePoint now) const;
    /** @brief 只复制当前在线广告，不复制活动计数/期限或生成第二份中间投影。 */
    std::vector<PluginInstanceAdvertisement> CaptureAdvertisements(node_execution::TimePoint now) const;
    /** @brief 撤销所有可见实例，不清冻结端点身份、替换隔离或未归还信用。
     * 身份容量只能在外围停止通信并排空后，销毁整个目录、建立新节点代次时重新取得。
     */
    std::vector<node_execution::PluginRemoved> Clear(node_execution::PluginRemovalReason reason);

    std::size_t Count(node_execution::TimePoint now) const;

private:
    struct InstanceRecord
    {
        node_execution::PluginInstance instance;
        bool registered = true;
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
    void RemoveInstance(const std::string& instanceId);
    bool MatchesToken(const node_execution::PluginInstance& instance, const node_execution::RuntimeToken& token) const;

    PluginCatalogOptions m_options;
    /// 每端点保留最后接纳的冻结身份；撤销/失租不删除，不参与路由直到完整重登记。
    std::unordered_map<std::string, InstanceRecord> m_instances;
    /// 替换后只保留真实未退出的信用；归零可删除，隔离 UUID 独立继续保留。
    std::unordered_map<std::string, RetiredInvocations> m_retiredInstances;
    std::unordered_set<std::string> m_replacedInstanceIds;
    std::map<std::pair<std::string, std::string>, PluginRouteBucket> m_pluginsByRelease;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_CATALOG_H

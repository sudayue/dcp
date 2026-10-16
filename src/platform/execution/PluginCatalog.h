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
#include "contracts/ExecutionContract.h"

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
        RegisterStatus resultStatus, std::string resultMessage, node_execution::PluginInstance resultInstance,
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
    node_execution::PluginInstance instance;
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
    explicit PluginCatalog(PluginCatalogOptions options = {});

    /** @brief 校验完整冻结登记后提交实例及路由；拒绝或准备失败保留原目录和在途信用。 */
    RegisterResult RegisterPlugin(PluginInstanceAdvertisement command, node_execution::TimePoint now);
    bool Touch(const node_execution::RuntimeToken& expected, node_execution::TimePoint now);

    std::optional<node_execution::PluginRemoved> Remove(
        const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
    );

    /** @brief 按精确发布、合同与字节预算原子预留活实例；完成尾部须 Release。 */
    std::optional<node_execution::PluginTarget> Reserve(
        const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize,
        node_execution::TimePoint now, std::string_view expectedInstanceId = {}
    );
    /** @brief 准确实例的在途派发完成；已删除实例的迟到释放无效。 */
    void Release(const node_execution::PluginTarget& target) noexcept;
    /** @brief 不复制描述地核对完整实例令牌及实时租约。 */
    bool Contains(const node_execution::RuntimeToken& token, node_execution::TimePoint now) const;
    std::optional<node_execution::PluginInstance> Find(std::string_view instanceId, node_execution::TimePoint now)
        const;

    std::vector<node_execution::PluginRemoved> Expire(node_execution::TimePoint now);
    node_execution::PluginProjection Capture(node_execution::TimePoint now) const;
    std::vector<node_execution::PluginRemoved> Clear(node_execution::PluginRemovalReason reason);

    std::size_t Count(node_execution::TimePoint now) const;

private:
    struct PluginRouteBucket
    {
        std::vector<std::string> instanceIds;
        std::size_t roundRobinCursor = 0;
    };

    void RemoveRouteMember(const node_execution::PluginInstance& instance);
    RegisterResult CommitRegistration(
        node_execution::PluginInstance instance, std::optional<node_execution::PluginRemoved> replaced
    );
    void RemoveInstance(const std::string& instanceId);
    bool MatchesToken(const node_execution::PluginInstance& instance, const node_execution::RuntimeToken& token) const;

    PluginCatalogOptions m_options;
    std::unordered_map<std::string, node_execution::PluginInstance> m_instances;
    /// 已撤销但尚有预留的同进程容量；不参与实时路由，同 UUID 重登记须继承计数。
    std::unordered_map<std::string, node_execution::PluginInstance> m_retiredInstances;
    std::map<std::pair<std::string, std::string>, PluginRouteBucket> m_pluginsByRelease;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_CATALOG_H

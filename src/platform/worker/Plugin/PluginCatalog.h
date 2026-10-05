/**
 * @file PluginCatalog.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_CATALOG_H
#define DCP_WORKER_PLUGIN_PLUGIN_CATALOG_H

#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "PluginTypes.h"
#include "common/Execution/ExecutionContract.h"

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
        RegisterStatus resultStatus, std::string resultMessage, worker::PluginInstance resultInstance,
        std::optional<worker::PluginRemoved> replacedInstance = std::nullopt
    )
        : status(resultStatus)
        , message(std::move(resultMessage))
        , instance(std::move(resultInstance))
        , replaced(std::move(replacedInstance))
    {
    }

    RegisterStatus status = RegisterStatus::kInvalid;
    std::string message;
    worker::PluginInstance instance;
    std::optional<worker::PluginRemoved> replaced;

    bool IsSuccess() const;
    bool IsChanged() const;
};

struct PluginCatalogOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
};

/**
 * @brief Worker Plugin 实例状态表与索引
 */
class PluginCatalog
{
public:
    explicit PluginCatalog(PluginCatalogOptions options = {});

    RegisterResult ReplaceVerified(const worker::RegisterPluginCommand& command, worker::TimePoint now);
    bool Touch(const worker::RuntimeToken& expected, worker::TimePoint now);

    std::optional<worker::PluginRemoved> Remove(
        const worker::RuntimeToken& expected, worker::PluginRemovalReason reason
    );

    /** @brief 按精确发布、操作、schema 和本次字节预算选择活实例。 */
    std::optional<worker::PluginTarget> Select(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, worker::TimePoint now
    );
    /** @brief 原子预留首次派发容量；按在途数/运行容量选择，完成尾部须 Release。 */
    std::optional<worker::PluginTarget> Reserve(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, worker::TimePoint now
    );
    /** @brief 准确实例的在途派发完成；已删除实例的迟到释放无效。 */
    void Release(const worker::RuntimeToken& target);
    std::optional<worker::PluginInstance> SelectInstance(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes, worker::TimePoint now
    );
    /** @brief 不复制描述地核对完整实例令牌及实时租约。 */
    bool Contains(const worker::RuntimeToken& token, worker::TimePoint now) const;
    std::optional<worker::PluginInstance> Find(std::string_view instanceId, worker::TimePoint now) const;

    std::vector<worker::PluginRemoved> Expire(worker::TimePoint now);
    worker::PluginProjection Capture(worker::TimePoint now) const;
    std::vector<worker::PluginRemoved> Clear(worker::PluginRemovalReason reason);

    std::size_t Count(worker::TimePoint now) const;

private:
    struct PluginRouteBucket
    {
        std::vector<std::string> instanceIds;
        std::size_t roundRobinCursor = 0;
    };

    void RemoveRouteMember(const worker::PluginInstance& instance);
    void RemoveInstance(const std::string& instanceId);
    bool MatchesToken(const worker::PluginInstance& instance, const worker::RuntimeToken& token) const;

    PluginCatalogOptions m_options;
    std::unordered_map<std::string, worker::PluginInstance> m_instances;
    std::map<std::pair<std::string, std::string>, PluginRouteBucket> m_pluginsByRelease;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_CATALOG_H

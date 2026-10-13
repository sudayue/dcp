/**
 * @file PluginDirectory.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_PLATFORM_EXECUTION_PLUGIN_DIRECTORY_H
#define DCP_PLATFORM_EXECUTION_PLUGIN_DIRECTORY_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <bthread/mutex.h>

#include "PluginCatalog.h"
#include "contracts/ExecutionContract.h"

namespace dcp {
class PluginDirectory;

/**
 * @brief 一次准确实例容量预留，移动交付所有权，析构自动归还。
 * @note 借用目录；持有者必须先排空全部预留再销毁目录。移动后的对象仅可析构或重新赋值。
 */
class PluginReservation
{
public:
    PluginReservation(PluginReservation&& other) noexcept;
    PluginReservation& operator=(PluginReservation&& other) noexcept;
    ~PluginReservation() noexcept;
    PluginReservation(const PluginReservation&) = delete;
    PluginReservation& operator=(const PluginReservation&) = delete;
    /** @brief 借用本次固定目标，引用不得越过预留对象生命周期。 */
    const node_execution::PluginTarget& Target() const noexcept;

private:
    friend class PluginDirectory;
    PluginReservation(PluginDirectory& directory, node_execution::PluginTarget target) noexcept;
    void Release() noexcept;
    PluginDirectory* m_directory;
    node_execution::PluginTarget m_target;
};

struct PluginDirectoryOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
    std::function<node_execution::TimePoint()> clockNow;
    /// 本节点输入上限，单位字节。
    std::size_t maxInputSize = std::numeric_limits<std::size_t>::max();
};

/**
 * @brief Worker Plugin 实例状态表与索引
 */
class PluginDirectory
{
public:
    explicit PluginDirectory(PluginDirectoryOptions options = {});

    RegisterResult RegisterPlugin(const node_execution::RegisterPluginCommand& command);
    bool Touch(const node_execution::RuntimeToken& expected);

    std::optional<node_execution::PluginRemoved> Remove(
        const node_execution::RuntimeToken& expected, node_execution::PluginRemovalReason reason
    );

    /** @brief 原子预留首次派发容量；按在途数/运行容量选择，预留覆盖完成与发起尾部。 */
    std::optional<PluginReservation> Reserve(
        const PluginSelection& selection, std::size_t inputSize, std::size_t maxResultSize,
        std::string_view expectedInstanceId = {}
    );
    /** @brief 不复制描述地核对完整实例令牌及实时租约。 */
    bool Contains(const node_execution::RuntimeToken& token) const;
    std::optional<node_execution::PluginInstance> Find(std::string_view instanceId) const;

    std::vector<node_execution::PluginRemoved> Expire();
    std::vector<node_execution::PluginRemoved> Expire(node_execution::TimePoint now);
    node_execution::PluginProjection Capture() const;
    std::vector<node_execution::PluginRemoved> Clear(node_execution::PluginRemovalReason reason);

    std::size_t Count() const;

private:
    friend class PluginReservation;
    void Release(const node_execution::PluginTarget& target) noexcept;
    node_execution::TimePoint Now() const;
    PluginDirectoryOptions m_options;
    mutable bthread::Mutex m_mutex;
    PluginCatalog m_catalog;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_EXECUTION_PLUGIN_DIRECTORY_H

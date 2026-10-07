/**
 * @file PluginDirectory.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_PLATFORM_RUNTIME_EXECUTION_PLUGIN_DIRECTORY_H
#define DCP_PLATFORM_RUNTIME_EXECUTION_PLUGIN_DIRECTORY_H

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

#include "common/Execution/ExecutionContract.h"
#include "core/execution/PluginCatalog.h"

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
    const worker::PluginTarget& Target() const noexcept;

private:
    friend class PluginDirectory;
    PluginReservation(PluginDirectory& directory, worker::PluginTarget target) noexcept;
    void Release() noexcept;
    PluginDirectory* m_directory;
    worker::PluginTarget m_target;
};

struct PluginDirectoryOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
    std::function<worker::TimePoint()> clockNow;
    std::size_t maxInputBytes = std::numeric_limits<std::size_t>::max();
};

/**
 * @brief Worker Plugin 实例状态表与索引
 */
class PluginDirectory
{
public:
    explicit PluginDirectory(PluginDirectoryOptions options = {});

    RegisterResult ReplaceVerified(const worker::RegisterPluginCommand& command);
    bool Touch(const worker::RuntimeToken& expected);

    std::optional<worker::PluginRemoved> Remove(
        const worker::RuntimeToken& expected, worker::PluginRemovalReason reason
    );

    /** @brief 原子预留首次派发容量；按在途数/运行容量选择，预留覆盖完成与发起尾部。 */
    std::optional<PluginReservation> Reserve(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes,
        std::string_view expectedInstanceId = {}
    );
    /** @brief 不复制描述地核对完整实例令牌及实时租约。 */
    bool Contains(const worker::RuntimeToken& token) const;
    std::optional<worker::PluginInstance> Find(std::string_view instanceId) const;

    std::vector<worker::PluginRemoved> Expire();
    std::vector<worker::PluginRemoved> Expire(worker::TimePoint now);
    worker::PluginProjection Capture() const;
    std::vector<worker::PluginRemoved> Clear(worker::PluginRemovalReason reason);

    std::size_t Count() const;

private:
    friend class PluginReservation;
    void Release(const worker::PluginTarget& target) noexcept;
    worker::TimePoint Now() const;
    PluginDirectoryOptions m_options;
    mutable bthread::Mutex m_mutex;
    PluginCatalog m_catalog;
};

}  // namespace dcp

#endif  // DCP_PLATFORM_RUNTIME_EXECUTION_PLUGIN_DIRECTORY_H

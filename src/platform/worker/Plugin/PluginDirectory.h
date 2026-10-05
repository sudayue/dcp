/**
 * @file PluginDirectory.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H
#define DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H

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
#include "common/Execution/ExecutionContract.h"

namespace dcp {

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

    std::optional<worker::PluginTarget> Select(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes
    );
    /** @brief 原子预留首次派发容量；按在途数/运行容量选择，完成尾部须 Release。 */
    std::optional<worker::PluginTarget> Reserve(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes
    );
    /** @brief 准确实例的在途派发完成；已删除实例的迟到释放无效。 */
    void Release(const worker::RuntimeToken& target);
    std::optional<worker::PluginInstance> SelectInstance(
        const PluginSelection& selection, std::size_t inputBytes, std::size_t maxResultBytes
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
    worker::TimePoint Now() const;
    PluginDirectoryOptions m_options;
    mutable bthread::Mutex m_mutex;
    PluginCatalog m_catalog;
};

}  // namespace dcp

#endif  // DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H

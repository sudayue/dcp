/**
 * @file PluginDirectory.h
 * @brief Worker Plugin 唯一状态权威
 */

#ifndef DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H
#define DCP_WORKER_PLUGIN_PLUGIN_DIRECTORY_H

#include <chrono>
#include <cstdint>
#include <functional>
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

    std::optional<worker::PluginRemoved> Remove(const worker::RuntimeToken& expected,
                                                worker::PluginRemovalReason reason);

    std::optional<worker::PluginTarget> Select(const PluginSelection& selection, std::size_t inputBytes,
                                               std::size_t maxResultBytes);
    std::optional<worker::PluginInstance> SelectInstance(const PluginSelection& selection, std::size_t inputBytes,
                                                         std::size_t maxResultBytes);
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

#ifndef DCP_PLUGINS_FAST_ACOUSTIC_PLUGIN_H
#define DCP_PLUGINS_FAST_ACOUSTIC_PLUGIN_H

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

#include "plugins/framework/api/Plugin.h"

class ThreadPool;

namespace dcp::plugin {
class InputSnapshotWriter;
}

namespace dcp::fast_acoustic_plugin {
inline constexpr std::string_view kPluginId = "dcp.acoustic";

/** @brief 已解析的实例部署选择；额度及快照策略由插件实现固定。 */
struct Configuration
{
    std::filesystem::path snapshotDirectory;
    std::size_t maxRunning = 8;
};

/**
 * @brief Bellhop 单断面插件实体，拥有发布合同、求解行为及本代后台资源。
 * @note 构造只建立发布属性和部署值；宿主取得所有权并冻结执行配置后才初始化资源。
 */
class FastAcousticPlugin final : public plugin::Plugin
{
public:
    explicit FastAcousticPlugin(Configuration configuration, std::string displayName = "Bellhop 已准备断面");
    ~FastAcousticPlugin() override;

    /** @brief 创建常驻求解池及原文快照写入器；部分失败的资源仍由本对象拥有并可排空。 */
    bool InitializeResources(const plugin::PluginExecutionConfig& configuration, std::string& error) override;
    /** @brief 按同一绝对期限关闭并排空求解池和快照 IO；不允许重新初始化已关闭对象。 */
    bool DrainResourcesUntil(std::chrono::steady_clock::time_point deadline) override;
    /** @brief 执行已准备断面；交付原物理输入并生成完整 binary 结果。 */
    plugin::ExecutorOutcome Execute(
        const plugin::ExecutionRequest& request, const plugin::PluginExecutionContext& context
    ) override;

private:
    std::filesystem::path m_snapshotDirectory;
    std::unique_ptr<ThreadPool> m_pool;
    std::unique_ptr<plugin::InputSnapshotWriter> m_snapshots;
};

}  // namespace dcp::fast_acoustic_plugin

#endif  // DCP_PLUGINS_FAST_ACOUSTIC_PLUGIN_H

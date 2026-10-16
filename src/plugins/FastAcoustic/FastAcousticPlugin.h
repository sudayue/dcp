#ifndef DCP_PLUGINS_FAST_ACOUSTIC_PLUGIN_H
#define DCP_PLUGINS_FAST_ACOUSTIC_PLUGIN_H

#include <cstddef>
#include <filesystem>
#include <string>

#include "contracts/PluginContract.h"

namespace dcp::plugin {
struct LoadedPlugin;
}

namespace dcp::fast_acoustic_plugin {

/** @brief 已解析的实例部署选择；额度及快照策略由插件实现固定。 */
struct Configuration
{
    std::size_t solverThreads = 1;
    std::filesystem::path snapshotDirectory;
};

/** @brief 形成单断面 calculate 的 JSON → Binary 公开 Compute 发布。
 * @param digest 实际程序 SHA-256，同时作为工程版本的构建元数据。
 *              空摘要仅供配置展示逻辑身份，不能用于登记或启动。
 */
PluginDefinition Descriptor(std::string digest);

/** @brief 装配独占执行器、常驻求解池及原文快照写入器。
 * @param descriptor 已由加载器核验静态身份的声学发布。
 * @param configuration 求解线程数及已解析的实例独占快照目录，按值接管。
 * @return 拥有执行器的加载结果；排空闭包借用同代执行器，仅在 Runtime 实际退出后调用。
 * @throws std::invalid_argument 线程数不在 1–8 范围或快照目录为空。
 * @note 排空失败时宿主须保留本代资源；资源创建异常由进程装配边界处理。
 */
plugin::LoadedPlugin CreatePlugin(PluginDefinition descriptor, Configuration configuration);

}  // namespace dcp::fast_acoustic_plugin

#endif  // DCP_PLUGINS_FAST_ACOUSTIC_PLUGIN_H

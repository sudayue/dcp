#ifndef DCP_FAST_ACOUSTIC_PLUGIN_H
#define DCP_FAST_ACOUSTIC_PLUGIN_H

#include <cstddef>
#include <string>
#include <string_view>

#include "contracts/PluginContract.h"

namespace dcp::fast_acoustic_plugin {
inline constexpr std::string_view kFastAcousticOperation = "solve_prepared_field";
inline constexpr std::size_t kMaxFastAcousticInputBytes = 60 * 1024 * 1024;
}  // namespace dcp::fast_acoustic_plugin

namespace dcp::plugin {
struct LoadedPlugin;
struct FastAcousticConfiguration;

/** @brief 形成已准备 Bellhop 断面的 JSON → Binary 公开 Compute 发布。
 * @param digest 实际程序的 SHA-256；完整摘要同时作为工程版本的构建元数据，区分同版本的不同构建。
 *              空摘要仅供配置描述读取逻辑身份，所得描述不能作为有效发布登记或启动。
 */
PluginDefinition FastAcousticDescriptor(std::string digest);

/** @brief 装配独占执行器、常驻求解池和独立快照线程。
 * @param descriptor 已由具体加载器核验静态身份的声学发布。
 * @param configuration 由配置入口建立的线程、工作和快照策略，按值交给执行器。
 * @return 拥有实现描述和执行器的正式加载结果，不保存配置借用；排空闭包借用本代执行器。
 * @throws std::invalid_argument 配置或资源策略无效。
 */
LoadedPlugin CreateFastAcousticPlugin(PluginDefinition descriptor, FastAcousticConfiguration configuration);
}  // namespace dcp::plugin

#endif  // DCP_FAST_ACOUSTIC_PLUGIN_H

#ifndef DCP_ACOUSTIC_PLUGIN_ACOUSTIC_PLUGIN_H
#define DCP_ACOUSTIC_PLUGIN_ACOUSTIC_PLUGIN_H

#include <cstddef>
#include <filesystem>
#include <string>
#include <string_view>

#include "contracts/PluginContract.h"

namespace dcp::acoustic_plugin {
inline constexpr std::string_view kSolvePreparedFieldOperation = "solve_prepared_field";
inline constexpr std::size_t kMaxPreparedFieldInputBytes = 60 * 1024 * 1024;
}  // namespace dcp::acoustic_plugin

namespace dcp::plugin {
struct LoadedPlugin;
struct PluginProcessOptions;

/** @brief 形成已准备 Bellhop 断面的 JSON → Binary 公开 Compute 发布。 */
PluginDefinition AcousticDescriptor(std::string digest);

/** @brief 校验实例启用操作所需的声学配置，不创建执行器或启动宿主。
 * 不读取环境数据；线程、工作额度和异步快照策略由本插件维护。
 * @throws std::invalid_argument 配置违反断面求解资源合同。
 */
void ValidateAcousticConfiguration(const PluginProcessOptions& options, const std::filesystem::path& configPath);

/** @brief 装配独占执行器、常驻求解池和独立快照线程。
 * @param descriptor 已由具体加载器核验静态身份的声学发布。
 * @param options 通用宿主策略，只在本次装配调用期间借用。
 * @param configPath 插件实例配置；可缺失，使用固定资源默认值。
 * @return 拥有实现描述和执行器的正式加载结果，不保存配置借用；排空闭包借用本代执行器。
 * @throws std::invalid_argument 配置或资源策略无效。
 */
LoadedPlugin CreateAcousticPlugin(
    PluginDefinition descriptor, const PluginProcessOptions& options, const std::filesystem::path& configPath
);
}  // namespace dcp::plugin

#endif  // DCP_ACOUSTIC_PLUGIN_ACOUSTIC_PLUGIN_H

#ifndef DCP_ACOUSTIC_PLUGIN_ACOUSTIC_PLUGIN_H
#define DCP_ACOUSTIC_PLUGIN_ACOUSTIC_PLUGIN_H

#include <filesystem>
#include <string>
#include <string_view>

#include "contracts/PluginContract.h"

namespace dcp::acoustic_plugin {
inline constexpr std::string_view kCalculateOperation = "calculate";
inline constexpr std::string_view kSolveSectionOperation = "solve_section";
}  // namespace dcp::acoustic_plugin

namespace dcp::plugin {
struct LoadedPlugin;
struct PluginProcessOptions;

/** @brief 形成正式声学双操作发布；实例启用子集由通用宿主冻结。 */
PluginDefinition AcousticDescriptor(std::string digest);

/** @brief 校验实例启用操作所需的声学配置，不创建执行器或启动宿主。
 * 只有启用 calculate 时读取并核验数据目录；求解实例不要求环境文件。
 * @throws std::invalid_argument calculate 缺少配置或数据目录无效。
 */
void ValidateAcousticConfiguration(const PluginProcessOptions& options, const std::filesystem::path& configPath);

/** @brief 按实例启用操作装配独占执行器与工作流，读取并冻结插件自己的数据目录。
 * @param descriptor 已由具体加载器核验静态身份的声学发布。
 * @param options 通用宿主策略，只在本次装配调用期间借用。
 * @param configPath 插件实例配置；只有启用 calculate 时要求数据集清单。
 * @return 拥有实现描述、执行器和可选工作流的正式加载结果，不保存配置借用。
 * @throws std::invalid_argument 配置、数据目录或内存窗口策略无效。
 */
LoadedPlugin CreateAcousticPlugin(
    PluginDefinition descriptor, const PluginProcessOptions& options, const std::filesystem::path& configPath
);
}  // namespace dcp::plugin

#endif  // DCP_ACOUSTIC_PLUGIN_ACOUSTIC_PLUGIN_H

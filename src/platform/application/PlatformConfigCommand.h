/** @brief 部署配置的只读检查、描述及候选生成，不监听或改写源文件。 */
#ifndef DCP_PLATFORM_APPLICATION_PLATFORM_CONFIG_COMMAND_H
#define DCP_PLATFORM_APPLICATION_PLATFORM_CONFIG_COMMAND_H

#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>

#include <nlohmann/json_fwd.hpp>

namespace dcp {
struct PlatformOptions;
/** @brief 从已校验的实际配置构造运维描述，启动和独立描述共用。 */
nlohmann::json DescribePlatformOptions(const PlatformOptions& options);
enum class PlatformCommandMode
{
    kRun,
    kDescribe,
    kCheck,
    kConfigureRole,
    kConfigurePluginEndpoint,
};
struct PlatformConfigCommand
{
    PlatformCommandMode mode = PlatformCommandMode::kRun;
    std::filesystem::path configPath = "conf/platform.yaml";
    std::string role;
    std::string pluginEndpoint;
    /// 仅迁移此旧地址的本机绑定；缺失、空值或其他有效地址原样交付源正文。
    std::optional<std::string> expectedPluginEndpoint;
    std::optional<std::string> rpcEndpoint;
    std::optional<std::string> controlEndpoint;
    std::optional<int> httpPort;
};
/** @brief 解析互斥的配置工具模式及覆盖值；未知、重复或不适用参数抛出异常。 */
PlatformConfigCommand ParsePlatformConfigCommand(int argc, char* argv[]);
/** @brief 执行配置工具模式到给定输出；普通启动返回 false，工具成功返回 true，不创建运行组件。 */
bool RunPlatformConfigCommand(const PlatformConfigCommand& command, std::ostream& output);
}  // namespace dcp
#endif

#ifndef DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PACKAGE_H
#define DCP_PLUGINS_FRAMEWORK_APPLICATION_PLUGIN_PACKAGE_H

#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

namespace dcp {
class YamlReader;
}

namespace dcp::plugin {
/** @brief 已解析的 ABI 包、作者业务默认值及静态宿主属性。 */
struct PluginPackage
{
    enum class Identity
    {
        kBuiltin,
        kModel
    };

    std::string component;
    std::filesystem::path library;
    nlohmann::json defaults;
    nlohmann::json descriptionFiles;
    Identity identity;
    bool snapshot;

    /** @brief 跟踪插件声明的附加业务描述输入，返回需要公开的实例字段。 */
    std::map<std::string, std::string> TrackDescription(
        const nlohmann::json& business, std::vector<std::string>& inputs
    ) const;

    /** @brief 核对清单、架构及包内文件，并记录影响实例描述的文件路径。 */
    static PluginPackage Read(
        const std::filesystem::path& directory, std::string_view architecture, std::vector<std::string>& inputs
    );
    /** @brief 以实例 plugin_config 覆盖包内业务默认值。 */
    nlohmann::json BusinessConfiguration(const YamlReader* instance) const;
};
}  // namespace dcp::plugin
#endif

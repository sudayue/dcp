#include "PluginPackage.h"

#include <cstddef>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <system_error>
#include <utility>

#include <yaml-cpp/yaml.h>

#include "infra/config/YamlReader.h"

namespace dcp::plugin {
namespace {
namespace fs = std::filesystem;
using nlohmann::json;

json ReadObject(const fs::path& path, std::string_view description)
{
    std::ifstream stream(path);
    if (!stream) {
        throw std::invalid_argument("无法读取" + std::string(description) + " " + path.string());
    }
    auto value = json::parse(stream, nullptr, false);
    if (!value.is_object()) {
        throw std::invalid_argument(std::string(description) + "必须为有效的 JSON 对象 " + path.string());
    }
    return value;
}

fs::path PackageFile(
    const fs::path& package, const fs::path& relative, std::string_view description, std::vector<std::string>& inputs
)
{
    if (relative.empty() || relative.is_absolute()) {
        throw std::invalid_argument(std::string(description) + "必须使用包内相对路径");
    }
    auto path = (package / relative).lexically_normal();
    const auto inside = path.lexically_relative(package);
    if (inside.empty() || *inside.begin() == "..") {
        throw std::invalid_argument(std::string(description) + "不得越出插件包");
    }
    inputs.push_back(path.string());
    std::error_code error;
    auto resolved = fs::canonical(path, error);
    if (error || !fs::is_regular_file(resolved)) {
        throw std::invalid_argument(std::string(description) + "必须是存在的常规文件 " + path.string());
    }
    const auto resolvedRelative = resolved.lexically_relative(package);
    if (resolvedRelative.empty() || *resolvedRelative.begin() == "..") {
        throw std::invalid_argument(std::string(description) + "不得通过链接越出插件包");
    }
    return resolved;
}

json ReadOverride(const YAML::Node& node, std::size_t depth = 0)
{
    // YAML 别名可能形成环，JSON 业务配置始终是有限树。
    constexpr std::size_t kMaxDepth = 64;
    if (depth >= kMaxDepth) {
        throw std::invalid_argument("plugin_config 嵌套层数超过 64");
    }
    if (node.IsNull()) {
        return nullptr;
    }
    if (node.IsMap()) {
        auto value = json::object();
        for (const auto& item : node) {
            if (!item.first.IsScalar() || value.contains(item.first.Scalar())) {
                throw std::invalid_argument("plugin_config 的键必须为唯一的字符串");
            }
            value[item.first.Scalar()] = ReadOverride(item.second, depth + 1);
        }
        return value;
    }
    if (node.IsSequence()) {
        auto value = json::array();
        for (const auto& item : node) {
            value.push_back(ReadOverride(item, depth + 1));
        }
        return value;
    }
    const auto& text = node.Scalar();
    if (node.Tag() != "!" && node.Tag() != "tag:yaml.org,2002:str") {
        auto value = json::parse(text, nullptr, false);
        if (value.is_number() || value.is_boolean()) {
            return value;
        }
    }
    return text;
}

void ApplyOverrides(json& defaults, json overrides)
{
    for (auto& [key, value] : overrides.items()) {
        auto& current = defaults[key];
        if (current.is_object() && value.is_object()) {
            ApplyOverrides(current, std::move(value));
        } else {
            current = std::move(value);
        }
    }
}
}  // namespace

PluginPackage PluginPackage::Read(
    const fs::path& directory, std::string_view architecture, std::vector<std::string>& inputs
)
{
    const auto package = fs::canonical(directory);
    const auto manifestPath = PackageFile(package, "plugin.json", "插件清单", inputs);
    const auto manifest = ReadObject(manifestPath, "插件清单");
    for (const auto& [key, value] : manifest.items()) {
        if (key != "abi" && key != "arch" && key != "component" && key != "library" && key != "configuration" &&
            key != "description_files" && key != "identity" && key != "snapshot") {
            throw std::invalid_argument("未知插件清单字段：" + key);
        }
    }
    if (manifest.at("abi") != 1 || manifest.at("arch") != architecture) {
        throw std::invalid_argument("插件清单 ABI 或架构不匹配");
    }
    const auto component = manifest.at("component").get<std::string>();
    const auto library = PackageFile(package, manifest.at("library").get<std::string>(), "插件库", inputs);
    auto descriptionFiles = manifest.value("description_files", json::array());
    if (!descriptionFiles.is_array()) {
        throw std::invalid_argument("插件描述输入列表必须为数组");
    }
    const auto configuration = PackageFile(package, manifest.value("configuration", ""), "插件业务配置", inputs);
    auto defaults = ReadObject(configuration, "插件业务配置");
    const auto kind = manifest.value("identity", std::string("builtin"));
    if (kind != "builtin" && kind != "model") {
        throw std::invalid_argument("插件清单身份策略未知：" + kind);
    }
    const auto identity = kind == "model" ? Identity::kModel : Identity::kBuiltin;
    const auto snapshot = manifest.value("snapshot", false);
    return {component, library, std::move(defaults), std::move(descriptionFiles), identity, snapshot};
}

std::map<std::string, std::string> PluginPackage::TrackDescription(
    const json& business, std::vector<std::string>& inputs
) const
{
    std::map<std::string, std::string> description;
    for (const auto& dependency : descriptionFiles) {
        const auto key = dependency.at("directory").get<std::string>();
        const fs::path file(dependency.at("file").get<std::string>());
        if (file.empty() || file != file.filename() || file == "." || file == "..") {
            throw std::invalid_argument("描述输入必须声明单个文件名");
        }
        const auto value = business.find(key);
        if (value != business.end() && value->is_string() && !value->get_ref<const std::string&>().empty()) {
            auto directory = fs::absolute(value->get_ref<const std::string&>()).lexically_normal();
            description[key] = directory.string();
            inputs.push_back((directory / file).string());
        }
    }
    return description;
}

json PluginPackage::BusinessConfiguration(const YamlReader* instance) const
{
    auto business = defaults;
    if (!instance) {
        return business;
    }
    if (instance->Contains("plugin_config")) {
        const auto overrides = instance->Get<YAML::Node>("plugin_config");
        if (!overrides.IsMap()) {
            throw std::invalid_argument("plugin_config 必须为映射");
        }
        ApplyOverrides(business, ReadOverride(overrides));
    }
    return business;
}
}  // namespace dcp::plugin

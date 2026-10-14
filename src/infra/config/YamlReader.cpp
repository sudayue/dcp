/**
 * @file YamlReader.cpp
 * @brief YAML 基础路径读取器实现
 */

#include "YamlReader.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace dcp {

std::string ParseConfigPath(int argc, char* argv[], const std::string& defaultPath)
{
    constexpr char kConfigPrefix[] = "--config=";
    constexpr std::size_t kPrefixLength = sizeof(kConfigPrefix) - 1;
    for (int argumentIndex = 1; argumentIndex < argc; ++argumentIndex) {
        const char* argument = argv[argumentIndex];
        const std::size_t argumentLength = std::strlen(argument);
        if (argumentLength >= kPrefixLength && std::strncmp(argument, kConfigPrefix, kPrefixLength) == 0) {
            return std::string(argument + kPrefixLength);
        }
    }
    return defaultPath;
}

YamlReader::YamlReader(const std::filesystem::path& path)
{
    try {
        m_root = YAML::LoadFile(path.string());
    } catch (const std::exception& error) {
        throw std::runtime_error("无法加载 YAML 文件: " + path.string() + ", " + error.what());
    }

    if (m_root.IsNull()) {
        m_root = YAML::Node(YAML::NodeType::Map);
    }
    if (!m_root.IsMap()) {
        throw std::runtime_error("YAML 根节点必须是映射: " + path.string());
    }
}

bool YamlReader::Has(std::string_view path) const
{
    const YAML::Node node = FindNode(path);
    return node.IsDefined() && !node.IsNull();
}

bool YamlReader::Contains(std::string_view path) const
{
    return FindNode(path).IsDefined();
}

void YamlReader::RequireKeys(std::initializer_list<std::string_view> allowedKeys) const
{
    for (const auto& entry : m_root) {
        const auto key = Convert<std::string>(entry.first, "根节点键");
        if (std::find(allowedKeys.begin(), allowedKeys.end(), key) == allowedKeys.end()) {
            throw std::invalid_argument("不支持的 YAML 配置项：" + key);
        }
    }
}

YAML::Node YamlReader::FindNode(std::string_view path) const
{
    if (path.empty()) {
        return YAML::Node(YAML::NodeType::Undefined);
    }

    YAML::Node current;
    current.reset(m_root);
    std::size_t segmentStart = 0;
    while (segmentStart < path.size()) {
        const std::size_t separator = path.find('.', segmentStart);
        const std::size_t segmentEnd = separator == std::string_view::npos ? path.size() : separator;
        if (segmentEnd == segmentStart || !current.IsMap()) {
            return YAML::Node(YAML::NodeType::Undefined);
        }

        const std::string segment(path.substr(segmentStart, segmentEnd - segmentStart));
        const YAML::Node child = current[segment];
        if (!child.IsDefined()) {
            return YAML::Node(YAML::NodeType::Undefined);
        }
        current.reset(child);

        if (separator == std::string_view::npos) {
            break;
        }
        segmentStart = separator + 1;
    }
    return current;
}

}  // namespace dcp

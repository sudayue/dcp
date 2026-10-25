/**
 * @file YamlReader.cpp
 * @brief YAML 基础路径读取器实现
 */

#include "YamlReader.h"

#include <limits>
#include <string_view>
#include <utility>

namespace dcp {

std::string ParseConfigPath(int argc, char* argv[], const std::string& defaultPath)
{
    constexpr std::string_view kConfigPrefix = "--config=";
    for (int argumentIndex = 1; argumentIndex < argc; ++argumentIndex) {
        const std::string_view argument = argv[argumentIndex];
        if (argument.substr(0, kConfigPrefix.size()) == kConfigPrefix) {
            return std::string(argument.substr(kConfigPrefix.size()));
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

YamlReader YamlReader::FromNode(const YAML::Node& root)
{
    YamlReader reader;
    reader.m_root = YAML::Clone(root);
    if (reader.m_root.IsNull()) {
        reader.m_root = YAML::Node(YAML::NodeType::Map);
    }
    if (!reader.m_root.IsMap()) {
        throw std::runtime_error("候选 YAML 根节点必须是映射");
    }
    return reader;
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

std::size_t YamlReader::GetBytes(std::string_view mibPath, std::string_view legacyBytesPath, std::size_t defaultBytes)
    const
{
    if (!Contains(mibPath)) {
        if (!Contains(legacyBytesPath)) {
            return defaultBytes;
        }
        return Get<std::size_t>(legacyBytesPath);
    }
    if (Contains(legacyBytesPath)) {
        throw std::runtime_error(
            "YAML 内存配置项不能同时出现: " + std::string(mibPath) + " 与 " + std::string(legacyBytesPath)
        );
    }
    constexpr std::size_t kBytesPerMiB = 1024 * 1024;
    const auto mib = Get<std::size_t>(mibPath);
    if (mib > std::numeric_limits<std::size_t>::max() / kBytesPerMiB) {
        throw std::runtime_error("YAML 配置项换算为字节后超出 size_t 范围: " + std::string(mibPath));
    }
    return mib * kBytesPerMiB;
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
        const YAML::Node child = std::as_const(current)[segment];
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

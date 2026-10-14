/**
 * @file YamlReader.h
 * @brief YAML 基础路径读取器
 */

#ifndef DCP_INFRA_CONFIG_YAML_READER_H
#define DCP_INFRA_CONFIG_YAML_READER_H

#include <filesystem>
#include <initializer_list>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include <yaml-cpp/yaml.h>

namespace dcp {

/**
 * @brief 解析 `--config=<path>` 命令行参数
 * @param argc 参数数量
 * @param argv 参数数组
 * @param defaultPath 未提供参数时的默认路径
 * @return 配置文件路径
 */
std::string ParseConfigPath(int argc, char* argv[], const std::string& defaultPath);

/**
 * @class YamlReader
 * @brief 提供不包含业务默认值和业务校验的 YAML 基础读取能力
 */
class YamlReader
{
public:
    /**
     * @brief 加载 YAML 文件
     * @param path YAML 文件路径
     * @throws std::runtime_error 文件不可读或根节点不是映射时抛出
     */
    explicit YamlReader(const std::filesystem::path& path);

    /**
     * @brief 判断点分隔路径是否存在
     * @param path 例如 `worker.endpoint`
     * @return 路径存在且值非空时返回 true
     */
    bool Has(std::string_view path) const;

    /** @brief 判断配置键是否显式出现，包括 null；用于拒绝已移除的配置项 */
    bool Contains(std::string_view path) const;

    /** @brief 要求根节点只包含明确允许的键；未知或退役配置抛出 invalid_argument。
     * 不读取值或引入默认策略，允许键及其语义由所属配置边界确定。
     */
    void RequireKeys(std::initializer_list<std::string_view> allowedKeys) const;

    /**
     * @brief 读取指定路径并转换为目标类型
     * @param path 点分隔配置路径
     * @return 转换后的值
     * @throws std::runtime_error 路径缺失或类型不匹配时抛出
     */
    template <typename TValue>
    TValue Get(std::string_view path) const
    {
        const YAML::Node node = FindNode(path);
        if (!node.IsDefined() || node.IsNull()) {
            throw std::runtime_error("缺少 YAML 配置项: " + std::string(path));
        }
        return Convert<TValue>(node, path);
    }

    /**
     * @brief 读取指定路径，缺失或 null 时返回调用方提供的默认值
     * @param path 点分隔配置路径
     * @param defaultValue 路径缺失或 null 时使用的默认值
     * @return 配置值或默认值
     * @throws std::runtime_error 路径存在但类型不匹配时抛出
     */
    template <typename TValue>
    TValue GetOr(std::string_view path, TValue defaultValue) const
    {
        const YAML::Node node = FindNode(path);
        if (!node.IsDefined() || node.IsNull()) {
            return defaultValue;
        }
        return Convert<TValue>(node, path);
    }

    /**
     * @brief 读取指定路径并覆盖 target，缺失或 null 则保留 target 现有值
     * @param path 点分隔配置路径
     * @param target 待填充槽位；路径存在则覆盖，缺失则保留（通常已由 Options 默认初始化）
     * @throws std::runtime_error 路径存在但类型不匹配时抛出
     * @note 等价于 `target = GetOr(path, target)`，但槽位只出现一次且无需拷贝默认值
     */
    template <typename TValue>
    void Fill(std::string_view path, TValue& target) const
    {
        const YAML::Node node = FindNode(path);
        if (node.IsDefined() && !node.IsNull()) {
            target = Convert<TValue>(node, path);
        }
    }

private:
    template <typename TValue>
    static TValue Convert(const YAML::Node& node, std::string_view path)
    {
        try {
            return node.as<TValue>();
        } catch (const YAML::Exception& error) {
            throw std::runtime_error("YAML 配置项类型错误: " + std::string(path) + ", " + error.what());
        }
    }

    YAML::Node FindNode(std::string_view path) const;

    YAML::Node m_root;
};

}  // namespace dcp

#endif  // DCP_INFRA_CONFIG_YAML_READER_H

/**
 * @file PluginIdentity.h
 * @brief 跨进程共享的 Plugin 逻辑身份与派生键
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_IDENTITY_H
#define DCP_COMMON_PLUGIN_PLUGIN_IDENTITY_H

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace dcp {

/** @brief Plugin 的稳定业务类型 */
enum class PluginType
{
    kModel,
    kHost,
};

/** @brief Plugin 的复合逻辑身份 */
struct PluginKey
{
    PluginType type = PluginType::kModel;
    std::string subtype;
    std::int64_t id = 0;
};

/** @brief 对外展示和运行目录使用的最小 Plugin 信息 */
struct PluginInfo
{
    PluginKey key;
    std::string name;
};

/** @brief 比较两个 PluginKey 是否完全相同 */
bool operator==(const PluginKey& left, const PluginKey& right) noexcept;

/** @brief 比较两个 PluginKey 是否不同 */
bool operator!=(const PluginKey& left, const PluginKey& right) noexcept;

/** @brief 按 type、subtype、id 提供稳定排序 */
bool operator<(const PluginKey& left, const PluginKey& right) noexcept;

/**
 * @brief 校验 subtype 是否满足空值或 `[a-z0-9][a-z0-9_-]{0,63}`
 * @param subtype 待校验的 subtype
 * @return 合法时返回 true
 */
bool IsValidPluginSubtype(std::string_view subtype) noexcept;

/**
 * @brief 校验 PluginKey 的 subtype 与正数 id
 * @param key 待校验的逻辑身份
 * @return 合法时返回 true
 */
bool IsValidPluginKey(const PluginKey& key) noexcept;

/**
 * @brief 返回 Plugin 类型的稳定小写文本
 * @param type Plugin 类型
 * @return `model` 或 `host`
 */
std::string_view PluginTypeName(PluginType type) noexcept;

/**
 * @brief 从稳定小写文本解析 Plugin 类型
 * @param value 数据库或协议中的类型文本
 * @return 已知类型；未知值返回空
 */
std::optional<PluginType> ParsePluginType(std::string_view value) noexcept;

/**
 * @brief 从逻辑身份生成唯一 route_key
 * @param key 已校验或待校验的 PluginKey
 * @return `type/id` 或 `type/subtype/id`
 * @throws std::invalid_argument 当 key 非法时
 */
std::string MakeRouteKey(const PluginKey& key);

/**
 * @brief 从逻辑身份生成安装根目录下的相对路径
 * @param key 已校验或待校验的 PluginKey
 * @return `plugins/type/id` 或 `plugins/type/subtype/id`
 * @throws std::invalid_argument 当 key 非法时
 */
std::filesystem::path MakePluginRelativePath(const PluginKey& key);

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_IDENTITY_H

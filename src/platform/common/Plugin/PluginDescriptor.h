/** @file PluginDescriptor.h
 * @brief 稳定插件实现、操作合同及可接纳容量的值描述。
 */
#ifndef DCP_COMMON_PLUGIN_PLUGIN_DESCRIPTOR_H
#define DCP_COMMON_PLUGIN_PLUGIN_DESCRIPTOR_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/Execution/ExecutionPayload.h"

namespace dcp {

/** @brief 插件实现来源，不参与操作或执行方式的分派。 */
enum class PluginSource
{
    kBuiltin,
    kExternal,
};

/** @brief 一个操作的输入或输出数据合同。 */
struct PayloadSchema
{
    std::string id;
    std::uint32_t version = 1;
    execution_contract::PayloadEncoding encoding = execution_contract::PayloadEncoding::kJson;
};

/** @brief 可被路由的业务操作及其输入输出合同。 */
struct PluginOperation
{
    std::string name;
    PayloadSchema input;
    PayloadSchema output;
};

/** @brief 单个进程实例声明的容量；运行时同时约束数量和字节。 */
struct PluginCapacity
{
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxQueuedBytes = 64 * 1024 * 1024;
    std::size_t maxInputBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};

/** @brief 已发布实现的完整描述；instance_id 与端点由实时目录另行持有。 */
struct PluginDescriptor
{
    std::string pluginId;
    std::string displayName;
    PluginSource source = PluginSource::kBuiltin;
    std::string adapter;
    std::string version;
    std::string packageDigest;
    std::vector<PluginOperation> operations;
    PluginCapacity limits;
};

/** @brief 一次调用冻结的实现与输入合同；不根据来源替换实现。 */
struct PluginSelection
{
    std::string pluginId;
    std::string version;
    std::string packageDigest;
    std::string operation;
    PayloadSchema input;
};

bool operator==(const PayloadSchema& left, const PayloadSchema& right) noexcept;
bool operator==(const PluginOperation& left, const PluginOperation& right) noexcept;
bool operator==(const PluginCapacity& left, const PluginCapacity& right) noexcept;
bool operator==(const PluginDescriptor& left, const PluginDescriptor& right) noexcept;
bool operator!=(const PluginDescriptor& left, const PluginDescriptor& right) noexcept;

/** @brief 检查 1～128 字节的小写标识，首字符必须为字母，不含路径或 URL 转义。 */
bool IsValidPluginId(std::string_view value) noexcept;
/** @brief 检查有限长度的精确版本文本；禁止控制字符、空白和路径分隔符。 */
bool IsValidPluginVersion(std::string_view value) noexcept;
/** @brief 检查 SHA-256 的 64 个小写十六进制字符表示。 */
bool IsValidPackageDigest(std::string_view value) noexcept;
/** @brief 返回来源的稳定协议文本；无效枚举返回空。 */
std::string_view PluginSourceName(PluginSource source) noexcept;
/** @brief 校验外部描述；成功返回 std::nullopt，失败返回中文原因。 */
std::optional<std::string> ValidatePluginDescriptor(const PluginDescriptor& descriptor);
/** @brief 查找已校验描述的操作；返回借用指针，寿命不超过 descriptor。 */
const PluginOperation* FindPluginOperation(const PluginDescriptor& descriptor, std::string_view operation) noexcept;
/** @brief 比较同一发布的身份与业务合同；展示名和实例容量不参与比较。 */
bool IsSamePluginDefinition(const PluginDescriptor& left, const PluginDescriptor& right) noexcept;
/** @brief 判断精确标识、版本、内容摘要、操作和输入合同是否全部匹配。 */
bool MatchesPlugin(const PluginDescriptor& descriptor, const PluginSelection& selection) noexcept;

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_DESCRIPTOR_H

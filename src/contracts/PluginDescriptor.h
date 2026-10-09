/** @file PluginDescriptor.h
 * @brief 稳定插件实现、操作合同及可接纳容量的值描述。
 */
#ifndef DCP_CONTRACTS_PLUGIN_DESCRIPTOR_H
#define DCP_CONTRACTS_PLUGIN_DESCRIPTOR_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "PayloadEncoding.h"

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
enum class PluginOperationKind
{
    kCompute,
    kWorkflow,
};

enum class PluginOperationVisibility
{
    kPublic,
    kInternal,
};

struct PluginOperation
{
    std::string name;
    PayloadSchema input;
    PayloadSchema output;
    PluginOperationKind kind = PluginOperationKind::kCompute;
    PluginOperationVisibility visibility = PluginOperationVisibility::kPublic;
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

/** @brief 已启用操作的实际输入输出上限；不能超出发布允许的实例上限。 */
struct PluginOperationCapability
{
    std::string operation;
    std::size_t maxInputBytes = 16 * 1024 * 1024;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};

/** @brief 一次实例冻结的启用操作和逻辑会话容量；不改变完整发布定义。 */
struct PluginInstancePolicy
{
    std::vector<PluginOperationCapability> enabledOperations;
    std::size_t maxLiveSessions = 64;
};

/** @brief 发布定义与一次实例的启用子集分别表达，子集差异不改变发布身份。 */
struct PluginAdvertisement
{
    PluginDescriptor definition;
    std::vector<PluginOperationCapability> enabledOperations;
    std::size_t maxLiveSessions = 64;
};

/** @brief 节点报告的真实插件实例，不包含进程内时钟或运维投影。 */
struct PluginInstanceAdvertisement
{
    std::string instanceId;
    std::string rpcEndpoint;
    std::string instanceName;
    PluginAdvertisement advertisement;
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
bool operator!=(const PayloadSchema& left, const PayloadSchema& right) noexcept;
bool operator==(const PluginOperation& left, const PluginOperation& right) noexcept;
bool operator==(const PluginCapacity& left, const PluginCapacity& right) noexcept;
bool operator==(const PluginDescriptor& left, const PluginDescriptor& right) noexcept;
bool operator!=(const PluginDescriptor& left, const PluginDescriptor& right) noexcept;
bool operator==(const PluginOperationCapability& left, const PluginOperationCapability& right) noexcept;
bool operator==(const PluginInstancePolicy& left, const PluginInstancePolicy& right) noexcept;
bool operator==(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept;
/** @brief 比较完整实例广告，包括展示名、端点、发布定义及启用能力；向量顺序参与相等判断。 */
bool operator==(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept;
bool operator!=(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept;
/** @brief 比较完整的冻结执行选择，包含发布、操作与输入 schema。 */
bool operator==(const PluginSelection& left, const PluginSelection& right) noexcept;
bool operator!=(const PluginSelection& left, const PluginSelection& right) noexcept;
/** @brief 未配置实例策略时启用完整定义，容量沿用发布运行/排队总额；显式策略保持原值供边界校验。 */
PluginAdvertisement MakePluginAdvertisement(
    PluginDescriptor definition, const std::optional<PluginInstancePolicy>& policy = std::nullopt
);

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
std::optional<std::string> ValidatePluginAdvertisement(const PluginAdvertisement& advertisement);
/** @brief 精确匹配发布、已启用操作、schema 和该操作的实际字节预算。 */
bool MatchesPluginAdvertisement(
    const PluginAdvertisement& advertisement, const PluginSelection& selection, std::size_t inputBytes,
    std::size_t maxResultBytes
) noexcept;
/** @brief 使用实例已冻结的完整定义与策略直接匹配，不在路由热路径复制发布描述。 */
bool MatchesPluginAdvertisement(
    const PluginDescriptor& definition, const PluginInstancePolicy& policy, const PluginSelection& selection,
    std::size_t inputBytes, std::size_t maxResultBytes
) noexcept;
/** @brief 判断精确标识、版本、内容摘要、操作和输入合同是否全部匹配。 */
bool MatchesPlugin(const PluginDescriptor& descriptor, const PluginSelection& selection) noexcept;

}  // namespace dcp

#endif  // DCP_CONTRACTS_PLUGIN_DESCRIPTOR_H

/** @file PluginContract.h
 * @brief 纯发布身份、完整操作合同及执行选择。
 */
#ifndef DCP_CONTRACTS_PLUGIN_CONTRACT_H
#define DCP_CONTRACTS_PLUGIN_CONTRACT_H

#include <dcp/plugin/Types.h>

namespace dcp {
/** @brief 外部元数据接纳限额；同一字段沿冻结内部调用链传递时不重复扫描。 */
inline constexpr std::size_t kMaxPluginIdBytes = 128;
inline constexpr std::size_t kMaxPluginOperationNameBytes = 128;
inline constexpr std::size_t kMaxPluginDisplayNameBytes = 512;
inline constexpr std::size_t kMaxPluginInstanceNameBytes = 128;
inline constexpr std::size_t kMaxPluginOperationCount = 64;
/** @brief Model 组合字段的独立元数据限额，完整身份还须满足 pluginId 限额。 */
inline constexpr std::size_t kMaxModelFunctionTypeBytes = 128;
inline constexpr std::size_t kMaxModelIdBytes = 128;
/** @brief 校验正式边界编码，缺失或未知返回诊断。 */
std::optional<std::string> ValidatePayloadEncoding(PayloadEncoding encoding);
/** @brief 返回载荷编码的规范小写名称；未指定或未知编码返回空视图。 */
std::string_view PayloadEncodingName(PayloadEncoding encoding) noexcept;
/** @brief 归一化类型和数字 ID 后构造 Model 身份；空字段、超长或无效数字返回缺失。
 * 类型按 ASCII 转小写，ID 为去除前导零的正十进制；是否登记由目录查询判断。
 */
std::optional<std::string> MakeModelPluginId(std::string_view functionType, std::string_view modelId);
bool IsValidModelFunctionType(std::string_view type);

/** @brief 申请某个逻辑插件的操作，版本尚由平台冻结表选择。 */
struct PluginOperationRef
{
    std::string pluginId;
    std::string operation;
    /// 非 HTTP 调用可明确选择输出；未指定使用目标操作默认值。
    PayloadEncoding outputEncoding = PayloadEncoding::kUnspecified;
    friend bool operator==(const PluginOperationRef&, const PluginOperationRef&) noexcept = default;
};

/** @brief 一次调用冻结的精确发布和操作；编码由操作定义维护。 */
struct PluginSelection
{
    PluginRelease release;
    std::string operation;
    friend bool operator==(const PluginSelection&, const PluginSelection&) noexcept = default;
};

/** @brief 校验发布身份的非空、字节上限及语义版本；不检查字符集合、目录冲突、实例配置或路由。 */
std::optional<std::string> ValidatePluginRelease(const PluginRelease& release);
/** @brief 从已校验操作集合借用操作，借用不越过集合生命周期。 */
const PluginOperation* FindPluginOperation(
    const std::vector<PluginOperation>& operations, std::string_view name
) noexcept;
/** @brief 请求未指定编码时选择操作默认值；未知或不属于支持集合时返回缺失。 */
std::optional<PayloadEncoding> ResolveOutputEncoding(
    const PluginOperation& operation, PayloadEncoding requested = PayloadEncoding::kUnspecified
) noexcept;

/** @brief 核对已冻结的发布与操作选择。 */
bool MatchesPluginSelection(const PluginContract& contract, const PluginSelection& selection) noexcept;
}  // namespace dcp
#endif  // DCP_CONTRACTS_PLUGIN_CONTRACT_H

/** @file PluginContract.h
 * @brief 纯发布身份、完整操作合同及执行选择。
 */
#ifndef DCP_CONTRACTS_PLUGIN_CONTRACT_H
#define DCP_CONTRACTS_PLUGIN_CONTRACT_H

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "PluginVersion.h"

namespace dcp::execution_contract {
/** @brief 输入输出的业务编码；未绑定调用可待定，正式执行不得使用未指定值。 */
enum class PayloadEncoding
{
    kUnspecified,
    kJson,
    kProtobuf,
    kBinary,
};
}  // namespace dcp::execution_contract

namespace dcp {
using execution_contract::PayloadEncoding;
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
/** @brief 归一化类型和数字 ID 后构造 Model 身份；空字段、超长或无效数字返回缺失。
 * 类型按 ASCII 转小写，ID 为去除前导零的正十进制；是否登记由目录查询判断。
 */
std::optional<std::string> MakeModelPluginId(std::string_view functionType, std::string_view modelId);

/** @brief 可被路由的业务操作及其输入输出合同。 */
enum class PluginOperationKind
{
    kCompute,
    kWorkflow,
};

/** @brief 注册即允许根调用和 Workflow 子调用；实例启用能力独立维护。 */
struct PluginOperation
{
    std::string name;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    PayloadEncoding outputEncoding = PayloadEncoding::kUnspecified;
    PluginOperationKind kind = PluginOperationKind::kCompute;
};

/** @brief 精确发布身份，不包含展示、实例配置或运行负载。 */
struct PluginRelease
{
    std::string pluginId;
    std::string version;
};

/** @brief 申请某个逻辑插件的操作，版本尚由平台冻结表选择。 */
struct PluginOperationRef
{
    std::string pluginId;
    std::string operation;
};
bool operator==(const PluginOperationRef& left, const PluginOperationRef& right) noexcept;

/** @brief 一次调用冻结的精确发布和操作；编码由操作定义维护。 */
struct PluginSelection
{
    PluginRelease release;
    std::string operation;
};

bool operator==(const PluginRelease& left, const PluginRelease& right) noexcept;
bool operator!=(const PluginRelease& left, const PluginRelease& right) noexcept;
bool operator==(const PluginOperation& left, const PluginOperation& right) noexcept;
bool operator==(const PluginSelection& left, const PluginSelection& right) noexcept;
bool operator!=(const PluginSelection& left, const PluginSelection& right) noexcept;
/** @brief 校验发布身份的非空、字节上限及语义版本；不检查字符集合、目录冲突、实例配置或路由。 */
std::optional<std::string> ValidatePluginRelease(const PluginRelease& release);
/** @brief 从已校验操作集合借用操作，借用不越过集合生命周期。 */
const PluginOperation* FindPluginOperation(
    const std::vector<PluginOperation>& operations, std::string_view name
) noexcept;
/** @brief 一个发布的完整业务合同；展示信息和部署预算不参与合同一致性。 */
struct PluginContract
{
    PluginRelease release;
    std::vector<PluginOperation> operations;
    /** @brief 校验发布身份与完整操作集合，不涉及部署或运行生命周期。 */
    std::optional<std::string> Validate() const;
    /** @brief 精确核对发布身份和注册操作。 */
    bool Matches(const PluginSelection& selection) const noexcept;
};
bool operator==(const PluginContract& left, const PluginContract& right) noexcept;
bool operator!=(const PluginContract& left, const PluginContract& right) noexcept;

}  // namespace dcp
#endif  // DCP_CONTRACTS_PLUGIN_CONTRACT_H

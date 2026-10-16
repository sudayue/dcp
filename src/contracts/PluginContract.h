/** @file PluginContract.h
 * @brief 稳定插件实现、操作合同及可接纳容量的值描述。
 */
#ifndef DCP_CONTRACTS_PLUGIN_CONTRACT_H
#define DCP_CONTRACTS_PLUGIN_CONTRACT_H

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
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
/** @brief 校验正式边界编码，缺失或未知返回诊断。 */
std::optional<std::string> ValidatePayloadEncoding(PayloadEncoding encoding);
/** @brief 由目录组合键构造规范 Model 身份；无效字段返回缺失。
 * 类型按 ASCII 转小写，ID 为去除前导零的正十进制；不改变既定类型拼写。
 */
std::optional<std::string> MakeModelPluginId(std::string_view functionType, std::string_view modelId);

/** @brief 可被路由的业务操作及其输入输出合同。 */
enum class PluginOperationKind
{
    kCompute,
    kWorkflow,
};

/** @brief 操作调用边界，不表示实例是否启用操作。
 * Public 可作为根入口或子调用；Internal 仅允许有效 Workflow 父任务的子调用，跨插件还须声明依赖。
 */
enum class PluginOperationVisibility
{
    kPublic,
    kInternal,
};

struct PluginOperation
{
    std::string name;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    PayloadEncoding outputEncoding = PayloadEncoding::kUnspecified;
    PluginOperationKind kind = PluginOperationKind::kCompute;
    PluginOperationVisibility visibility = PluginOperationVisibility::kPublic;
};

/** @brief 单个进程实例声明的容量；运行时同时约束数量和字节。 */
struct PluginCapacity
{
    std::size_t maxRunning = 1;
    std::size_t maxQueued = 64;
    std::size_t maxQueuedSize = 64 * 1024 * 1024;  ///< 排队输入总量上限，字节。
    std::size_t maxInputSize = 16 * 1024 * 1024;   ///< 单次输入上限，字节。
    std::size_t maxResultSize = 64 * 1024 * 1024;  ///< 单次结果上限，字节。
};

/** @brief 精确发布身份，不包含展示、实例配置或运行负载。 */
struct PluginRelease
{
    std::string pluginId;
    std::string version;
    std::string packageDigest;
};
/** @brief 根接纳时冻结所有在线插件的最高发布，整棵任务树共享同一不可变值。 */
using PluginReleaseSnapshot = std::map<std::string, PluginRelease>;

/** @brief 已启用操作的实际输入输出上限；不能超出发布允许的实例上限。 */
struct PluginOperationCapability
{
    std::string operation;
    std::size_t maxInputSize = 16 * 1024 * 1024;   ///< 单次输入上限，字节。
    std::size_t maxResultSize = 64 * 1024 * 1024;  ///< 单次结果上限，字节。
};

/** @brief 一次实例实际启用的操作和逻辑会话容量；默认策略由宿主明确建立。 */
struct PluginCapabilities
{
    std::vector<PluginOperationCapability> enabledOperations;
    std::size_t maxLiveSessions = 64;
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

/** @brief 流来源允许逻辑请求或精确选择；不会用缺字段的发布表达请求。 */
using PluginOperationRequest = std::variant<PluginOperationRef, PluginSelection>;
/** @brief 已绑定选择是否满足来源的逻辑操作或完整精确约束。 */
bool MatchesOperationRequest(const PluginOperationRequest& request, const PluginSelection& selection) noexcept;

bool operator==(const PluginRelease& left, const PluginRelease& right) noexcept;
bool operator!=(const PluginRelease& left, const PluginRelease& right) noexcept;
bool operator==(const PluginOperation& left, const PluginOperation& right) noexcept;
bool operator==(const PluginCapacity& left, const PluginCapacity& right) noexcept;
bool operator==(const PluginOperationCapability& left, const PluginOperationCapability& right) noexcept;
bool operator==(const PluginCapabilities& left, const PluginCapabilities& right) noexcept;
bool operator==(const PluginSelection& left, const PluginSelection& right) noexcept;
bool operator!=(const PluginSelection& left, const PluginSelection& right) noexcept;
/** @brief 基础发布字段校验；不检查目录冲突、实例配置或路由。 */
std::optional<std::string> ValidatePluginRelease(const PluginRelease& release);
/** @brief 单个操作的基础合同；操作集合和实例启用关系由所属模块维护。 */
std::optional<std::string> ValidatePluginOperation(const PluginOperation& operation);
/** @brief 从已校验操作集合借用操作，借用不越过集合生命周期。 */
const PluginOperation* FindPluginOperation(
    const std::vector<PluginOperation>& operations, std::string_view name
) noexcept;
enum class PluginCapabilityFailure
{
    kContractNotFound,
    kOperationDisabled,
    kBudgetUnsupported
};
using PluginCapabilityMatch = std::variant<const PluginOperation*, PluginCapabilityFailure>;
struct PluginDefinition
{
    PluginRelease release;
    std::string displayName;
    std::vector<PluginOperation> operations;
    PluginCapacity limits;
    /** @brief 装配或登记边界建立有效定义，诊断包含出错字段；不持有运行生命周期。 */
    std::optional<std::string> Validate() const;
    /** @brief 精确的发布、操作和输入合同一致；实例启用与实际容量由调用场景另行判断。 */
    bool Matches(const PluginSelection& selection) const noexcept;
    /** @brief 目录根据已冻结实际能力解析一次操作，成功指针只借用当前发布记录。 */
    PluginCapabilityMatch CheckCapabilities(
        const std::vector<PluginOperationCapability>& enabled, const PluginSelection& selection, std::size_t inputSize,
        std::size_t resultSize
    ) const noexcept;
    /** @brief 核对操作合同、启用状态和字节预算；不判断目录租约或实时负载。 */
    bool Supports(
        const PluginCapabilities& capabilities, const PluginSelection& selection, std::size_t inputSize,
        std::size_t resultSize
    ) const noexcept;
    /** @brief 同发布业务合同一致；展示名与实例配置上限允许不同。 */
    bool HasSameDefinition(const PluginDefinition& other) const noexcept;
};
struct PluginAdvertisement
{
    PluginDefinition definition;
    PluginCapabilities capabilities;
    /** @brief 尚未建立广告时不隐式赋予逻辑会话容量。 */
    PluginAdvertisement() { capabilities.maxLiveSessions = 0; }
    /** @brief 从完整定义和明确的实际能力建立广告，字段约束由 Validate 检查。 */
    PluginAdvertisement(PluginDefinition definition, PluginCapabilities capabilities)
        : definition(std::move(definition))
        , capabilities(std::move(capabilities))
    {
    }

    /** @brief 验证发布与本实例启用子集、实际字节上限，默认值不会隐式启用操作。 */
    std::optional<std::string> Validate() const;
    /** @brief 核对操作合同、启用状态和字节预算；不判断目录租约或实时负载。 */
    bool Supports(const PluginSelection& selection, std::size_t inputSize, std::size_t resultSize) const noexcept;
    /** @brief Runtime 已核对发布与编码后，只检查本实例的启用操作及真实字节预算。 */
    bool AllowsOperation(std::string_view name, std::size_t inputSize, std::size_t resultSize) const noexcept;
};
/** @brief 节点目录报告的真实实例，身份与冻结发布、能力分别持有。 */
struct PluginInstanceAdvertisement
{
    std::string instanceId;
    std::string rpcEndpoint;
    std::string instanceName;
    PluginAdvertisement advertisement;
};

bool operator==(const PluginDefinition& left, const PluginDefinition& right) noexcept;
bool operator!=(const PluginDefinition& left, const PluginDefinition& right) noexcept;
bool operator==(const PluginAdvertisement& left, const PluginAdvertisement& right) noexcept;
bool operator==(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept;
bool operator!=(const PluginInstanceAdvertisement& left, const PluginInstanceAdvertisement& right) noexcept;

}  // namespace dcp
#endif  // DCP_CONTRACTS_PLUGIN_CONTRACT_H

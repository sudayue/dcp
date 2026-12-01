#ifndef DCP_PLUGIN_TYPES_H
#define DCP_PLUGIN_TYPES_H

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dcp::execution_contract {
/** @brief 跨内部层级共享的执行结果码 */
enum class ExecutionCode
{
    kSucceeded,
    kInvalidArgument,
    kNotFound,
    kUnavailable,
    kExecutionFailed,
    kTimeout,
    kTransportFailure,
    kInstanceMismatch,
    kInternal,
    kCancelled,
    kStopping,
    kNotDispatched,
};

/** @brief 失败响应携带的执行事实；不代表执行排空状态。 */
enum class ExecutionFact
{
    kUnspecified,
    kNotStarted,
    kMayContinue,
};
/** @brief 失败结果不拥有成功载荷；code 必须为失败码，输入由构造入口或信任边界校验。 */
struct ExecutionFailure
{
    ExecutionCode code = ExecutionCode::kInternal;
    std::string diagnostics;
    std::optional<int> externalCode = std::nullopt;
    ExecutionFact fact = ExecutionFact::kUnspecified;
    /** @brief 建立失败分支；成功码、未知状态码或未知执行事实抛出 std::invalid_argument。 */
    static ExecutionFailure Create(
        ExecutionCode code, ExecutionFact fact = ExecutionFact::kUnspecified, std::string diagnostics = {},
        std::optional<int> externalCode = std::nullopt
    );
    /** @brief 确认未启动，不能覆盖可能继续的事实。 */
    void ConfirmNotStarted();
    friend bool operator==(const ExecutionFailure&, const ExecutionFailure&) noexcept = default;
};
/** @brief 输入输出的业务编码；未绑定调用可待定，正式执行不得使用未指定值。 */
enum class PayloadEncoding
{
    kUnspecified,
    kJson,
    kProtobuf,
    kBinary,
    kCbor,
};
}  // namespace dcp::execution_contract

namespace dcp {
using execution_contract::PayloadEncoding;
/** @brief 接受 1、1.0、1.0.0 及合法预发布/构建标记，允许 Model 的 V/v 前缀。 */
bool IsValidPluginVersion(std::string_view value) noexcept;

/** @brief 可被路由的业务操作；注册即允许根调用和合法父任务的子调用。 */
struct PluginOperation
{
    std::string name;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    /// 缺省输出；单次已选编码由执行绑定维护。
    PayloadEncoding outputEncoding = PayloadEncoding::kUnspecified;
    std::vector<PayloadEncoding> outputEncodings;
    PluginOperation() = default;
    /** @brief 声明单输出操作，支持集合自动为默认编码的单元素集合。 */
    PluginOperation(std::string name, PayloadEncoding inputEncoding, PayloadEncoding outputEncoding);
    /** @brief 声明多输出操作；集合归一为枚举顺序，重复、空集合及非法默认由合同校验拒绝。 */
    PluginOperation(
        std::string name, PayloadEncoding inputEncoding, PayloadEncoding outputEncoding,
        std::vector<PayloadEncoding> outputEncodings
    );
    friend bool operator==(const PluginOperation&, const PluginOperation&) noexcept = default;
};

/** @brief 精确发布身份，不包含展示、实例配置或运行负载。 */
struct PluginRelease
{
    std::string pluginId;
    std::string version;
    friend bool operator==(const PluginRelease&, const PluginRelease&) noexcept = default;
};

/** @brief 一个发布的完整业务合同；展示信息和部署预算不参与合同一致性。 */
struct PluginContract
{
    PluginRelease release;
    std::vector<PluginOperation> operations;
    /** @brief 校验发布身份与完整操作集合，不涉及部署或运行生命周期。 */
    std::optional<std::string> Validate() const;
    friend bool operator==(const PluginContract&, const PluginContract&) noexcept = default;
};

/** @brief 发布或模型包允许部署达到的上限；不表示实际配置或实时占用。 */
struct PluginPublishedLimits
{
    std::size_t maxActiveExecutions = 0;
    std::size_t maxQueuedTasks = 0;
    std::size_t maxQueuedInputBytes = 0;
    std::size_t maxInputBytes = 0;
    std::size_t maxResultBytes = 0;
    /** @brief 活动数、输入及结果上限为正；允许排队时字节预算为正。 */
    std::optional<std::string> Validate() const;
    friend bool operator==(const PluginPublishedLimits&, const PluginPublishedLimits&) noexcept = default;
};
/** @brief 本实例已启用的完整操作合同及实际单次字节上限。 */
struct EnabledOperation
{
    PluginOperation operation;
    std::size_t maxInputBytes = 0;
    std::size_t maxResultBytes = 0;
    friend bool operator==(const EnabledOperation&, const EnabledOperation&) noexcept = default;
};

}  // namespace dcp

#endif  // DCP_PLUGIN_TYPES_H

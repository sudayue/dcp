/**
 * @file ExecutionContract.h
 * @brief Platform 与 Plugin 的共同执行值合同
 */

#ifndef DCP_CONTRACTS_EXECUTION_CONTRACT_H
#define DCP_CONTRACTS_EXECUTION_CONTRACT_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include "ExecutionPayload.h"
#include "PluginContract.h"

namespace dcp::execution_contract {

/** @brief 已由平台适配层校验的单次业务执行输入。 */
struct ExecutionRequest
{
    std::string requestId;
    std::string operation;
    ExecutionPayload input;
};

/** @brief 未绑定的业务调用；不表达执行实例或父任务权限。 */
struct ExecutionCall
{
    PluginRelease target;
    ExecutionRequest request;
    std::uint64_t remainingTimeoutMs = 120000;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
};
/** @brief 控制端冻结的完整执行绑定；线上请求必须包含全部身份。 */
struct ExecutionBinding
{
    std::string taskId;
    std::string rootTaskId;
    std::string controlInstanceId;
    std::string nodeInstanceId;
    std::string pluginInstanceId;
};
struct BoundExecution
{
    PluginRelease target;
    ExecutionRequest request;
    std::uint64_t remainingTimeoutMs = 120000;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
    ExecutionBinding binding;
    std::string requesterInstanceId;
};
/** @brief 子调用申请只能表达父来源，不包含尚未选择的执行绑定。 */
struct ChildInvocation
{
    PluginRelease target;
    ExecutionRequest request;
    std::uint64_t remainingTimeoutMs = 120000;
    std::size_t maxResultBytes = 64 * 1024 * 1024;
    std::string callerTaskId;
    std::string expectedNodeInstanceId;
    std::string requesterInstanceId;
    std::string callerPluginInstanceId;
    std::string expectedControlInstanceId;
};
/** @brief 执行确认仅传绑定、合同和长度，不拥有或伪造零字节输入载荷。 */
struct ExecutionAuthorization
{
    PluginSelection selection;
    ExecutionBinding binding;
    std::string requestId;
    std::uint64_t remainingTimeoutMs = 0;
    std::size_t maxResultBytes = 0;
    std::size_t inputBytes = 0;
    std::string requesterInstanceId;
};

/** @brief 成功执行的实际实现和进程实例回执。 */
struct ExecutionReceipt
{
    PluginRelease target;
    std::string operation;
    std::string pluginInstanceId;
};

/** @brief 提取各阶段已经校验的发布、操作与输入合同，不复制业务字节或消费权。 */
template <typename TInvocation>
PluginSelection MakePluginSelection(const TInvocation& invocation)
{
    return {invocation.target, invocation.request.operation, invocation.request.input.Schema()};
}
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
/** @brief 正式成功结果拥有完整业务载荷及必需的实际回执。 */
struct ExecutionSuccess
{
    ExecutionPayload result;
    ExecutionReceipt receipt;
};
/** @brief 失败结果不拥有成功载荷；code 必须为失败码，输入由构造入口或信任边界校验。 */
struct ExecutionFailure
{
    ExecutionCode code = ExecutionCode::kInternal;
    std::string diagnostics;
    std::optional<int> externalCode = std::nullopt;
    ExecutionFact fact = ExecutionFact::kUnspecified;
};
/** @brief 成功/失败由互斥值分支表达；共同说明及对应分支字段直接读取。 */
struct ExecutionOutcome
{
    std::variant<ExecutionSuccess, ExecutionFailure> value = ExecutionFailure{};
    std::string message;

    /** @brief 建立完整成功结果；schema 或实际回执非法时抛出 std::invalid_argument。 */
    static ExecutionOutcome Succeeded(ExecutionPayload result, std::string message, ExecutionReceipt receipt);
    /** @brief 建立失败值；code 为 kSucceeded 时抛出 std::invalid_argument。 */
    static ExecutionOutcome Failed(ExecutionCode code, std::string message);
    /** @brief 建立带诊断与外部码的失败值；可能继续只报告事实，不证明真实退出。 */
    static ExecutionOutcome Failed(
        ExecutionCode code, std::string message, std::string diagnostics,
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    );
    /** @brief 可信适配层尚未发送执行时拒绝；保留失败码及未启动证明。 */
    static ExecutionOutcome Rejected(ExecutionCode code, std::string message);
    /** @brief 确认尚未启动；成功或可能继续的结果抛出 std::invalid_argument。 */
    void ConfirmNotStarted();
    bool WasNotStarted() const noexcept;
    bool ExecutionMayContinue() const noexcept;
    /** @brief 从结果分支推导状态码，不另存可分离的成功标志。 */
    ExecutionCode Code() const noexcept;
    bool IsSucceeded() const noexcept;
    /** @brief 移出成功载荷并清空原载荷；失败返回空 inline，不进行字节重编码。 */
    ExecutionPayload TakeResult() && noexcept;
    /** @brief 移出成功 inline 字节；引用分支误用抛出 std::bad_variant_access。 */
    std::string TakeResultData() &&;
};

/**
 * @brief 单次计算的完成通知；允许在发起函数返回前执行
 * @note 必须非空且只交付一次；正常失败通过结果交付，接纳后不得再向调用者抛异常。
 *       完成函数不得抛异常，也不得同步等待自身所在服务停止。
 */
using ExecutionDone = std::function<void(ExecutionOutcome)>;

}  // namespace dcp::execution_contract

#endif  // DCP_CONTRACTS_EXECUTION_CONTRACT_H

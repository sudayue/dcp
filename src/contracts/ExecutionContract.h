/**
 * @file ExecutionContract.h
 * @brief Platform 与 Plugin 的共同执行值合同
 */

#ifndef DCP_CONTRACTS_EXECUTION_CONTRACT_H
#define DCP_CONTRACTS_EXECUTION_CONTRACT_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>

#include "PluginContract.h"

namespace dcp::execution_contract {

/** @brief 已由平台适配层校验的单次业务执行输入。 */
struct ExecutionRequest
{
    std::string requestId;
    std::string operation;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    std::string inputData;
    ExecutionRequest() = default;
    ExecutionRequest(ExecutionRequest&&) noexcept = default;
    ExecutionRequest& operator=(ExecutionRequest&&) noexcept = default;
    ExecutionRequest(const ExecutionRequest&) = delete;
    ExecutionRequest& operator=(const ExecutionRequest&) = delete;
    /** @brief 接管原始输入字节；编码在绑定或执行边界校验，零字节是合法正文。 */
    ExecutionRequest(std::string requestId, std::string operation, PayloadEncoding inputEncoding, std::string inputData)
        : requestId(std::move(requestId))
        , operation(std::move(operation))
        , inputEncoding(inputEncoding)
        , inputData(std::move(inputData))
    {
    }
};

/** @brief 未绑定的业务调用；不表达执行实例或父任务权限。 */
struct ExecutionCall
{
    PluginRelease target;
    ExecutionRequest request;
    std::uint64_t remainingTimeout = 120000;       ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 64 * 1024 * 1024;  ///< 成功正文上限，字节。
    std::shared_ptr<const PluginReleaseSnapshot> frozenReleases;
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
    std::uint64_t remainingTimeout = 120000;       ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 64 * 1024 * 1024;  ///< 成功正文上限，字节。
    ExecutionBinding binding;
    std::string requesterInstanceId;
};
/** @brief 子调用申请只能表达父来源，不包含尚未选择的执行绑定。 */
struct ChildInvocation
{
    PluginRelease target;
    ExecutionRequest request;
    std::uint64_t remainingTimeout = 120000;       ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 64 * 1024 * 1024;  ///< 成功正文上限，字节。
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
    std::uint64_t remainingTimeout = 0;  ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 0;       ///< 成功正文上限，字节。
    std::size_t inputSize = 0;           ///< 完整输入正文长度，字节。
    std::string requesterInstanceId;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
};

/** @brief 调用的冻结合同、关联及正文长度，不包含输入或执行实例。 */
struct CallMetadata
{
    PluginSelection selection;
    std::string requestId;
    std::size_t inputSize = 0;           ///< 完整输入正文长度，字节。
    std::uint64_t remainingTimeout = 0;  ///< 剩余调用期限，毫秒。
    std::size_t maxResultSize = 0;       ///< 成功正文上限，字节。
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
};
/** @brief 子任务申请的父来源；具体执行绑定由控制端选择后建立。 */
struct ChildCallMetadata
{
    CallMetadata call;
    std::string callerTaskId;
    std::string expectedNodeInstanceId;
    std::string requesterInstanceId;
    std::string callerPluginInstanceId;
    std::string expectedControlInstanceId;
};

/** @brief 成功执行的实际实现和进程实例回执。 */
struct ExecutionReceipt
{
    PluginRelease target;
    std::string operation;
    std::string pluginInstanceId;
};
/** @brief 校验实际发布、操作及进程回执，不构造载荷或管理运行生命周期。 */
std::optional<std::string> ValidateExecutionReceipt(const ExecutionReceipt& receipt);

/** @brief 提取各阶段已经校验的发布、操作与输入合同，不复制业务字节或消费权。 */
template <typename TInvocation>
PluginSelection MakePluginSelection(const TInvocation& invocation)
{
    return {invocation.target, invocation.request.operation};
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
    PayloadEncoding resultEncoding;
    std::string resultData;
    ExecutionReceipt receipt;
    ExecutionSuccess(ExecutionSuccess&&) noexcept = default;
    ExecutionSuccess& operator=(ExecutionSuccess&&) noexcept = default;
    ExecutionSuccess(const ExecutionSuccess&) = delete;
    ExecutionSuccess& operator=(const ExecutionSuccess&) = delete;
    /** @brief 接管成功字节和实际回执；由成功构造入口建立完整合同。 */
    ExecutionSuccess(PayloadEncoding resultEncoding, std::string resultData, ExecutionReceipt receipt)
        : resultEncoding(resultEncoding)
        , resultData(std::move(resultData))
        , receipt(std::move(receipt))
    {
    }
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

    /** @brief 建立完整成功结果；编码或实际回执非法时抛出 std::invalid_argument。 */
    static ExecutionOutcome Succeeded(
        PayloadEncoding resultEncoding, std::string resultData, std::string message, ExecutionReceipt receipt
    );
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
    /** @brief 移出并清空成功字节，保留编码和回执；失败返回空字节，不重编码或复制。 */
    std::string TakeResultData() &&;
};

/**
 * @brief 单次计算的完成通知；允许在发起函数返回前执行
 * @note 必须非空且只交付一次；正常失败通过结果交付，接纳后不得再向调用者抛异常。
 *       完成函数不得抛异常，也不得同步等待自身所在服务停止。
 */
using ExecutionDone = std::function<void(ExecutionOutcome)>;

/** @brief Returned只证明业务返回，Drained另证明请求和完成捕获已销毁。 */
enum class ExecutionPhase
{
    kAccepted,
    kReturned,
    kDrained,
};

struct ExecutionProgress
{
    std::string stage;
    std::size_t completed = 0;
    std::size_t total = 0;
    /// 宿主按准确scope生成；0为尚未赋予版本的独立业务值，插件不能指定宿主版本。
    std::uint64_t revision = 0;
};
/** @brief 单份最新快照的共同边界；不接纳空阶段，total=0表示总量尚未知。 */
inline bool IsValidExecutionProgress(std::string_view stage, std::size_t completed, std::size_t total) noexcept
{
    return !stage.empty() && stage.size() <= 128 && (total == 0 || completed <= total);
}
inline bool IsValidExecutionProgress(const ExecutionProgress& progress) noexcept
{
    return IsValidExecutionProgress(progress.stage, progress.completed, progress.total);
}
/** @brief 仅比较共享版本合同；零版本本地值不能覆盖已赋版本值，不应用或修改任何状态。 */
inline bool IsNewerProgressRevision(
    const ExecutionProgress& incoming, const std::optional<ExecutionProgress>& current
) noexcept
{
    if (!current) {
        return true;
    }
    if (incoming.revision == 0) {
        return current->revision == 0;
    }
    return incoming.revision > current->revision;
}
struct ExecutionState
{
    std::string taskId;
    ExecutionPhase phase = ExecutionPhase::kAccepted;
    /// 正常缺失表示尚未交付逻辑结果；后续真实退出不改写该结果。
    std::optional<ExecutionCode> terminalCode;
    /// 与业务返回独立；请求取消不表示已退出。
    std::optional<ExecutionCode> stopReason;
    std::optional<ExecutionProgress> progress;
};

/** @brief 成功时缩短本跳剩余期限；本机插件端同时领取 scope 的一次执行权。 */
using TaskExecutionAuthorizer = std::function<std::optional<ExecutionOutcome>(ExecutionAuthorization&)>;
using ChildInvokePort = std::function<void(ChildInvocation, std::chrono::steady_clock::time_point, ExecutionDone)>;

}  // namespace dcp::execution_contract

namespace dcp {
/** @brief 中转端观察的交付事实；正文由最终调用方拥有，此值不冒充拥有型成功结果。 */
struct TaskDelivered
{
    PayloadEncoding encoding = PayloadEncoding::kUnspecified;
    std::size_t size;  ///< 实际交付正文长度，字节。
    execution_contract::ExecutionReceipt receipt;
};
struct TaskReport
{
    static TaskReport Failed(
        execution_contract::ExecutionCode code, std::string message, std::string diagnostics = {},
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    )
    {
        auto checked = execution_contract::ExecutionOutcome::Failed(
            code, std::move(message), std::move(diagnostics), externalCode, executionMayContinue
        );
        return {std::get<execution_contract::ExecutionFailure>(std::move(checked.value)), std::move(checked.message)};
    }
    void ConfirmNotStarted()
    {
        auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        if (!failure || ExecutionMayContinue()) {
            throw std::invalid_argument("已交付或可能继续的任务不能证明未启动");
        }
        failure->fact = execution_contract::ExecutionFact::kNotStarted;
    }
    std::variant<TaskDelivered, execution_contract::ExecutionFailure> value = execution_contract::ExecutionFailure{};
    std::string message;
    bool IsSucceeded() const noexcept { return std::holds_alternative<TaskDelivered>(value); }
    execution_contract::ExecutionCode Code() const noexcept
    {
        if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value)) {
            return failure->code;
        }
        return execution_contract::ExecutionCode::kSucceeded;
    }
    bool WasNotStarted() const noexcept
    {
        const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        return failure && failure->fact == execution_contract::ExecutionFact::kNotStarted;
    }
    bool ExecutionMayContinue() const noexcept
    {
        const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        return failure && failure->fact == execution_contract::ExecutionFact::kMayContinue;
    }
};
using TaskReportDone = std::function<void(TaskReport)>;
}  // namespace dcp

#endif  // DCP_CONTRACTS_EXECUTION_CONTRACT_H

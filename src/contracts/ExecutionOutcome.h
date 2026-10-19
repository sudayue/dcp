/** @file ExecutionOutcome.h
 * @brief 实际回执、失败事实、拥有正文的结果及交付报告。
 */
#ifndef DCP_CONTRACTS_EXECUTION_OUTCOME_H
#define DCP_CONTRACTS_EXECUTION_OUTCOME_H

#include <cstddef>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "PluginContract.h"

namespace dcp::execution_contract {
/** @brief 成功执行的实际实现和进程实例回执。 */
struct ExecutionReceipt
{
    PluginRelease target;
    std::string operation;
    std::string pluginInstanceId;
};
bool operator==(const ExecutionReceipt& left, const ExecutionReceipt& right) noexcept;
bool operator!=(const ExecutionReceipt& left, const ExecutionReceipt& right) noexcept;
/** @brief 校验实际发布、操作及进程回执，不构造载荷或管理运行生命周期。 */
std::optional<std::string> ValidateExecutionReceipt(const ExecutionReceipt& receipt);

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
    /** @brief 建立失败分支；成功码或未知执行事实抛出 std::invalid_argument。 */
    static ExecutionFailure Create(
        ExecutionCode code, std::string diagnostics = {}, std::optional<int> externalCode = std::nullopt,
        ExecutionFact fact = ExecutionFact::kUnspecified
    );
    /** @brief 确认未启动，不能覆盖可能继续的事实。 */
    void ConfirmNotStarted();
};
bool operator==(const ExecutionFailure& left, const ExecutionFailure& right) noexcept;
bool operator!=(const ExecutionFailure& left, const ExecutionFailure& right) noexcept;
/** @brief 成功/失败由互斥值分支表达；共同说明及对应分支字段直接读取。 */
struct ExecutionOutcome
{
    std::variant<ExecutionSuccess, ExecutionFailure> value = ExecutionFailure{};
    std::string message;

    /** @brief 建立完整成功结果；编码或实际回执非法时抛出 std::invalid_argument。 */
    static ExecutionOutcome Succeeded(
        PayloadEncoding resultEncoding, std::string resultData, std::string message, ExecutionReceipt receipt
    );
    /** @brief 建立带诊断与外部码的失败值；可能继续只报告事实，不证明真实退出。 */
    static ExecutionOutcome Failed(
        ExecutionCode code, std::string message, std::string diagnostics = {},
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

}  // namespace dcp::execution_contract

namespace dcp {
/** @brief 中转端观察的交付事实；正文由最终调用方拥有，此值不冒充拥有型成功结果。 */
struct TaskDelivered
{
    PayloadEncoding encoding = PayloadEncoding::kUnspecified;
    std::size_t size;  ///< 实际交付正文长度，字节。
    execution_contract::ExecutionReceipt receipt;
};
bool operator==(const TaskDelivered& left, const TaskDelivered& right) noexcept;
bool operator!=(const TaskDelivered& left, const TaskDelivered& right) noexcept;
struct TaskReport
{
    static TaskReport Failed(
        execution_contract::ExecutionCode code, std::string message, std::string diagnostics = {},
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    )
    {
        const auto fact = executionMayContinue ? execution_contract::ExecutionFact::kMayContinue
                                               : execution_contract::ExecutionFact::kUnspecified;
        return {
            execution_contract::ExecutionFailure::Create(code, std::move(diagnostics), externalCode, fact),
            std::move(message)
        };
    }
    void ConfirmNotStarted()
    {
        auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        if (!failure) {
            throw std::invalid_argument("已交付或可能继续的任务不能证明未启动");
        }
        failure->ConfirmNotStarted();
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
/** @brief 比较完整交付报告；不替代冻结合同、容量或部分匹配规则。 */
bool operator==(const TaskReport& left, const TaskReport& right) noexcept;
bool operator!=(const TaskReport& left, const TaskReport& right) noexcept;
using TaskReportDone = std::function<void(TaskReport)>;
}  // namespace dcp

#endif  // DCP_CONTRACTS_EXECUTION_OUTCOME_H

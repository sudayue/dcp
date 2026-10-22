/**
 * @file ExecutionOutcome.cpp
 * @brief Platform 与 Plugin 共用的执行结果、失败事实及完整值比较
 */

#include "ExecutionOutcome.h"

#include <stdexcept>
#include <utility>

#include "infra/identity/Uuid.h"

namespace dcp::execution_contract {

bool operator==(const ExecutionReceipt& left, const ExecutionReceipt& right) noexcept
{
    return left.target == right.target && left.operation == right.operation &&
           left.pluginInstanceId == right.pluginInstanceId;
}
bool operator!=(const ExecutionReceipt& left, const ExecutionReceipt& right) noexcept
{
    return !(left == right);
}
bool operator==(const ExecutionFailure& left, const ExecutionFailure& right) noexcept
{
    return left.code == right.code && left.diagnostics == right.diagnostics &&
           left.externalCode == right.externalCode && left.fact == right.fact;
}
bool operator!=(const ExecutionFailure& left, const ExecutionFailure& right) noexcept
{
    return !(left == right);
}

std::optional<std::string> ValidateExecutionReceipt(const ExecutionReceipt& receipt)
{
    if (ValidatePluginRelease(receipt.target) || receipt.operation.empty() ||
        receipt.operation.size() > kMaxPluginOperationNameBytes || !IsValidUuid(receipt.pluginInstanceId)) {
        return "实际执行回执必须具有有效发布、操作及进程身份";
    }
    return std::nullopt;
}
ExecutionFailure ExecutionFailure::Create(
    ExecutionCode code, std::string diagnostics, std::optional<int> externalCode, ExecutionFact fact
)
{
    switch (code) {
        case ExecutionCode::kInvalidArgument:
        case ExecutionCode::kNotFound:
        case ExecutionCode::kUnavailable:
        case ExecutionCode::kExecutionFailed:
        case ExecutionCode::kTimeout:
        case ExecutionCode::kTransportFailure:
        case ExecutionCode::kInstanceMismatch:
        case ExecutionCode::kInternal:
        case ExecutionCode::kCancelled:
        case ExecutionCode::kStopping:
        case ExecutionCode::kNotDispatched:
            break;
        case ExecutionCode::kSucceeded:
            throw std::invalid_argument("失败结果不能使用成功状态码");
        default:
            throw std::invalid_argument("失败结果状态码无效");
    }
    if (fact != ExecutionFact::kUnspecified && fact != ExecutionFact::kNotStarted &&
        fact != ExecutionFact::kMayContinue) {
        throw std::invalid_argument("失败执行事实无效");
    }
    return {code, std::move(diagnostics), externalCode, fact};
}
void ExecutionFailure::ConfirmNotStarted()
{
    if (fact == ExecutionFact::kMayContinue) {
        throw std::invalid_argument("未执行证明与继续执行事实冲突");
    }
    fact = ExecutionFact::kNotStarted;
}
void ExecutionOutcome::ConfirmNotStarted()
{
    auto* failure = std::get_if<ExecutionFailure>(&value);
    if (!failure) {
        throw std::invalid_argument("未执行证明与结果事实冲突");
    }
    failure->ConfirmNotStarted();
}
bool ExecutionOutcome::WasNotStarted() const noexcept
{
    const auto* failure = std::get_if<ExecutionFailure>(&value);
    return failure && failure->fact == ExecutionFact::kNotStarted;
}
bool ExecutionOutcome::ExecutionMayContinue() const noexcept
{
    const auto* failure = std::get_if<ExecutionFailure>(&value);
    return failure && failure->fact == ExecutionFact::kMayContinue;
}
ExecutionOutcome ExecutionOutcome::Rejected(ExecutionCode code, std::string message)
{
    return {ExecutionFailure::Create(code, {}, std::nullopt, ExecutionFact::kNotStarted), std::move(message)};
}
ExecutionOutcome ExecutionOutcome::Succeeded(
    PayloadEncoding resultEncoding, std::string resultData, std::string message, ExecutionReceipt receipt
)
{
    if (ValidatePayloadEncoding(resultEncoding) || ValidateExecutionReceipt(receipt)) {
        throw std::invalid_argument("正式成功结果必须具有有效输出合同、实际发布和进程回执");
    }
    return {ExecutionSuccess{resultEncoding, std::move(resultData), std::move(receipt)}, std::move(message)};
}
ExecutionOutcome ExecutionOutcome::Failed(
    ExecutionCode code, std::string message, std::string diagnostics, std::optional<int> externalCode,
    bool executionMayContinue
)
{
    const auto fact = executionMayContinue ? ExecutionFact::kMayContinue : ExecutionFact::kUnspecified;
    return {ExecutionFailure::Create(code, std::move(diagnostics), externalCode, fact), std::move(message)};
}
ExecutionCode ExecutionOutcome::Code() const noexcept
{
    if (const auto* failure = std::get_if<ExecutionFailure>(&value)) {
        return failure->code;
    }
    return ExecutionCode::kSucceeded;
}
bool ExecutionOutcome::IsSucceeded() const noexcept
{
    return std::holds_alternative<ExecutionSuccess>(value);
}
std::string ExecutionOutcome::TakeResultData() &&
{
    if (auto* success = std::get_if<ExecutionSuccess>(&value)) {
        return std::exchange(success->resultData, std::string{});
    }
    return {};
}

}  // namespace dcp::execution_contract

namespace dcp {
TaskReport TaskReport::Failed(
    execution_contract::ExecutionCode code, std::string message, std::string diagnostics,
    std::optional<int> externalCode, bool executionMayContinue
)
{
    const auto fact = executionMayContinue ? execution_contract::ExecutionFact::kMayContinue
                                           : execution_contract::ExecutionFact::kUnspecified;
    return {
        execution_contract::ExecutionFailure::Create(code, std::move(diagnostics), externalCode, fact),
        std::move(message)
    };
}
void TaskReport::ConfirmNotStarted()
{
    auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
    if (!failure) {
        throw std::invalid_argument("已交付或可能继续的任务不能证明未启动");
    }
    failure->ConfirmNotStarted();
}
bool operator==(const TaskDelivered& left, const TaskDelivered& right) noexcept
{
    return left.encoding == right.encoding && left.size == right.size && left.receipt == right.receipt;
}
bool operator!=(const TaskDelivered& left, const TaskDelivered& right) noexcept
{
    return !(left == right);
}
bool operator==(const TaskReport& left, const TaskReport& right) noexcept
{
    return left.value == right.value && left.message == right.message;
}
bool operator!=(const TaskReport& left, const TaskReport& right) noexcept
{
    return !(left == right);
}
}  // namespace dcp

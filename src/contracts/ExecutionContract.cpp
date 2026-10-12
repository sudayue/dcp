/**
 * @file ExecutionContract.cpp
 * @brief 跨 Master、Worker 与 Plugin 的统一内部执行合同实现
 */

#include "ExecutionContract.h"

#include <stdexcept>
#include <utility>

#include "ValueFormat.h"
#include "infra/identity/Uuid.h"

namespace dcp::execution_contract {

std::optional<std::string> ValidateExecutionReceipt(const ExecutionReceipt& receipt)
{
    if (ValidatePluginRelease(receipt.target) || !IsValidIdentifier(receipt.operation) ||
        !IsValidUuid(receipt.pluginInstanceId)) {
        return "实际执行回执必须具有有效发布、操作及进程身份";
    }
    return std::nullopt;
}
void ExecutionOutcome::ConfirmNotStarted()
{
    auto* failure = std::get_if<ExecutionFailure>(&value);
    if (!failure || failure->fact == ExecutionFact::kMayContinue) {
        throw std::invalid_argument("未执行证明与结果事实冲突");
    }
    failure->fact = ExecutionFact::kNotStarted;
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
    auto failure = Failed(code, std::move(message));
    failure.ConfirmNotStarted();
    return failure;
}
ExecutionOutcome ExecutionOutcome::Succeeded(ExecutionPayload result, std::string message, ExecutionReceipt receipt)
{
    if (ValidatePayloadEncoding(result.Encoding()) || ValidateExecutionReceipt(receipt)) {
        throw std::invalid_argument("正式成功结果必须具有有效输出合同、实际发布和进程回执");
    }
    return {ExecutionSuccess{std::move(result), std::move(receipt)}, std::move(message)};
}
ExecutionOutcome ExecutionOutcome::Failed(ExecutionCode code, std::string message)
{
    return Failed(code, std::move(message), {});
}
ExecutionOutcome ExecutionOutcome::Failed(
    ExecutionCode code, std::string message, std::string diagnostics, std::optional<int> externalCode,
    bool executionMayContinue
)
{
    if (code == ExecutionCode::kSucceeded) {
        throw std::invalid_argument("失败结果不能使用成功状态码");
    }
    auto fact = ExecutionFact::kUnspecified;
    if (executionMayContinue) {
        fact = ExecutionFact::kMayContinue;
    }
    return {ExecutionFailure{code, std::move(diagnostics), externalCode, fact}, std::move(message)};
}
ExecutionCode ExecutionOutcome::Code() const noexcept
{
    if (const auto* failure = std::get_if<ExecutionFailure>(&value)) {
        return failure->code;
    }
    if (IsSucceeded()) {
        return ExecutionCode::kSucceeded;
    }
    return ExecutionCode::kInternal;
}
bool ExecutionOutcome::IsSucceeded() const noexcept
{
    return std::holds_alternative<ExecutionSuccess>(value);
}
ExecutionPayload ExecutionOutcome::TakeResult() && noexcept
{
    if (auto* success = std::get_if<ExecutionSuccess>(&value)) {
        return std::exchange(success->result, ExecutionPayload{});
    }
    return {};
}
std::string ExecutionOutcome::TakeResultData() &&
{
    return std::move(*this).TakeResult().TakeBytes();
}

}  // namespace dcp::execution_contract

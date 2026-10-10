/** @brief 执行器候选结果；业务仅交付拥有字节，schema 和实际回执由 Runtime 建立。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTOR_OUTCOME_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTOR_OUTCOME_H

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "contracts/ExecutionContract.h"

namespace dcp::plugin {
struct ExecutorSuccess
{
    execution_contract::InlinePayload result;
};
struct ExecutorOutcome
{
    std::variant<ExecutorSuccess, execution_contract::ExecutionFailure> value;
    std::string message;

    static ExecutorOutcome Succeeded(std::string bytes, std::string message = {})
    {
        return {ExecutorSuccess{{PayloadSchema{}, std::move(bytes)}}, std::move(message)};
    }
    static ExecutorOutcome Succeeded(execution_contract::ExecutionPayload payload, std::string message = {})
    {
        auto schema = payload.Schema();
        return {ExecutorSuccess{{std::move(schema), std::move(payload).TakeInlineData()}}, std::move(message)};
    }
    static ExecutorOutcome Failed(execution_contract::ExecutionCode code, std::string message)
    {
        return Failed(code, std::move(message), {});
    }
    static ExecutorOutcome Failed(
        execution_contract::ExecutionCode code, std::string message, std::string diagnostics,
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    )
    {
        auto failure = execution_contract::ExecutionOutcome::Failed(
            code, std::move(message), std::move(diagnostics), externalCode, executionMayContinue
        );
        return {std::get<execution_contract::ExecutionFailure>(std::move(failure.value)), std::move(failure.message)};
    }
    static ExecutorOutcome Rejected(execution_contract::ExecutionCode code, std::string message)
    {
        auto result = Failed(code, std::move(message));
        result.ConfirmNotStarted();
        return result;
    }
    bool IsSucceeded() const noexcept { return std::holds_alternative<ExecutorSuccess>(value); }
    execution_contract::ExecutionCode Code() const noexcept
    {
        if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value)) {
            return failure->code;
        }
        return execution_contract::ExecutionCode::kSucceeded;
    }
    void ConfirmNotStarted()
    {
        auto& failure = std::get<execution_contract::ExecutionFailure>(value);
        if (failure.fact == execution_contract::ExecutionFact::kMayContinue) {
            throw std::invalid_argument("未执行证明与继续执行事实冲突");
        }
        failure.fact = execution_contract::ExecutionFact::kNotStarted;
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
    execution_contract::ExecutionPayload TakeResult() &&
    {
        auto& result = std::get<ExecutorSuccess>(value).result;
        return {std::move(result.schema), std::move(result.bytes)};
    }
    std::string TakeResultData() && { return std::move(std::get<ExecutorSuccess>(value).result.bytes); }
};
/** @brief 一次候选结果交付；可内联完成，回调和捕获销毁必须在 Runtime 锁外。 */
using ExecutorDone = std::function<void(ExecutorOutcome)>;
}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTOR_OUTCOME_H

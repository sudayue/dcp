/**
 * @file ExecutionContract.cpp
 * @brief 跨 Master、Worker 与 Plugin 的统一内部执行合同实现
 */

#include "ExecutionContract.h"

#include <stdexcept>
#include <utility>

#include "infra/identity/Uuid.h"

namespace dcp::execution_contract {

bool operator==(const ExecutionTarget& left, const ExecutionTarget& right) noexcept
{
    return left.pluginId == right.pluginId && left.version == right.version &&
           left.packageDigest == right.packageDigest;
}

bool operator!=(const ExecutionTarget& left, const ExecutionTarget& right) noexcept
{
    return !(left == right);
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
PluginSelection MakePluginSelection(const ExecutionInvocation& invocation)
{
    return {
        invocation.target.pluginId, invocation.target.version, invocation.target.packageDigest,
        invocation.request.operation, invocation.request.input.Schema()
    };
}
ExecutionOutcome ExecutionOutcome::Succeeded(std::string resultData, std::string message)
{
    return Succeeded(ExecutionPayload(PayloadSchema{}, std::move(resultData)), std::move(message));
}
ExecutionOutcome ExecutionOutcome::Succeeded(
    ExecutionPayload result, std::string message, std::optional<ExecutionReceipt> receipt
)
{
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
    return std::move(*this).TakeResult().TakeInlineData();
}

std::optional<ExecutionOutcome> ValidateExecutionResult(
    const ExecutionOutcome& outcome, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view expectedInstanceId
)
{
    if (!outcome.IsSucceeded()) {
        const auto* failure = std::get_if<ExecutionFailure>(&outcome.value);
        if (!failure) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行结果没有有效值分支");
        }
        if (failure->code == ExecutionCode::kSucceeded) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "失败结果不能使用成功状态码");
        }
        return std::nullopt;
    }
    const auto& success = std::get<ExecutionSuccess>(outcome.value);
    const auto& payload = success.result;
    if (!payload.SchemaId().empty() && payload.Schema() != outputSchema) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行器输出 schema 与登记合同不一致");
    }
    if (const auto& receipt = success.receipt; receipt) {
        if (receipt->target.pluginId != selected.pluginId || receipt->target.version != selected.version ||
            receipt->target.packageDigest != selected.packageDigest || receipt->operation != selected.operation ||
            !IsValidUuid(receipt->pluginInstanceId)) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "成功回执与固定实现不一致");
        }
        if (!expectedInstanceId.empty() && receipt->pluginInstanceId != expectedInstanceId) {
            return ExecutionOutcome::Failed(
                ExecutionCode::kInstanceMismatch, "成功回执的实际实例与本进程不符", {}, std::nullopt, true
            );
        }
    }
    return std::nullopt;
}

ExecutionOutcome PrepareExecutionResult(
    ExecutionOutcome outcome, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view instanceId
)
{
    if (auto failure = ValidateExecutionResult(outcome, selected, outputSchema, instanceId)) {
        return std::move(*failure);
    }
    if (!outcome.IsSucceeded()) {
        return outcome;
    }
    if (!IsValidUuid(instanceId)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "成功回执缺少有效的算法进程实例");
    }
    const auto message = outcome.message;
    auto payload = std::move(outcome).TakeResult();
    if (payload.IsInline()) {
        payload.SetInlineSchema(outputSchema);
    }
    ExecutionReceipt receipt{
        {selected.pluginId, selected.version, selected.packageDigest}, selected.operation, std::string(instanceId)
    };
    return ExecutionOutcome::Succeeded(std::move(payload), message, std::move(receipt));
}

}  // namespace dcp::execution_contract

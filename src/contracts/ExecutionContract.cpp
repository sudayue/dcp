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
    if (IsSucceeded() || m_executionMayContinue) {
        throw std::invalid_argument("未执行证明与结果事实冲突");
    }
    m_notStarted = true;
}
bool ExecutionOutcome::WasNotStarted() const noexcept
{
    return m_notStarted;
}

ExecutionOutcome ExecutionOutcome::Rejected(ExecutionCode code, std::string message)
{
    auto failure = Failed(code, std::move(message));
    failure.ConfirmNotStarted();
    return failure;
}

ExecutionOutcome::ExecutionOutcome(
    ExecutionCode code, ExecutionPayload result, std::string message, std::optional<int> externalCode,
    bool executionMayContinue
)
    : m_code(code)
    , m_result(std::move(result))
    , m_message(std::move(message))
    , m_externalCode(externalCode)
    , m_executionMayContinue(executionMayContinue)
{
}

PluginSelection MakePluginSelection(const ExecutionInvocation& invocation)
{
    return {
        invocation.target.pluginId,
        invocation.target.version,
        invocation.target.packageDigest,
        invocation.request.operation,
        {invocation.request.input.schemaId, invocation.request.input.schemaVersion, invocation.request.input.encoding}
    };
}

ExecutionOutcome ExecutionOutcome::Succeeded(std::string resultData, std::string message)
{
    ExecutionPayload result;
    result.body = std::move(resultData);
    return ExecutionOutcome(ExecutionCode::kSucceeded, std::move(result), std::move(message));
}

ExecutionOutcome ExecutionOutcome::Succeeded(
    ExecutionPayload result, std::string message, std::optional<ExecutionReceipt> receipt
)
{
    ExecutionOutcome outcome(ExecutionCode::kSucceeded, std::move(result), std::move(message));
    outcome.m_receipt = std::move(receipt);
    return outcome;
}

ExecutionOutcome ExecutionOutcome::Failed(ExecutionCode code, std::string message)
{
    if (code == ExecutionCode::kSucceeded) {
        throw std::invalid_argument("失败结果不能使用成功状态码");
    }
    return ExecutionOutcome(code, {}, std::move(message));
}

ExecutionOutcome ExecutionOutcome::Failed(
    ExecutionCode code, std::string message, std::string diagnostics, std::optional<int> externalCode,
    bool executionMayContinue
)
{
    if (code == ExecutionCode::kSucceeded) {
        throw std::invalid_argument("失败结果不能使用成功状态码");
    }
    ExecutionOutcome outcome(code, {}, std::move(message), externalCode, executionMayContinue);
    outcome.m_diagnostics = std::move(diagnostics);
    return outcome;
}

ExecutionCode ExecutionOutcome::Code() const noexcept
{
    return m_code;
}

bool ExecutionOutcome::IsSucceeded() const noexcept
{
    return m_code == ExecutionCode::kSucceeded;
}

const std::string& ExecutionOutcome::ResultData() const
{
    return m_result.InlineData();
}

const ExecutionPayload& ExecutionOutcome::Result() const noexcept
{
    return m_result;
}

ExecutionPayload ExecutionOutcome::TakeResult() && noexcept
{
    auto result = std::move(m_result);
    m_result.body = std::string{};
    return result;
}

std::string ExecutionOutcome::TakeResultData() &&
{
    return std::move(m_result).TakeInlineData();
}

const std::optional<ExecutionReceipt>& ExecutionOutcome::Receipt() const noexcept
{
    return m_receipt;
}

const std::string& ExecutionOutcome::Diagnostics() const noexcept
{
    return m_diagnostics;
}

bool ExecutionOutcome::ExecutionMayContinue() const noexcept
{
    return m_executionMayContinue;
}

std::optional<int> ExecutionOutcome::ExternalCode() const noexcept
{
    return m_externalCode;
}

const std::string& ExecutionOutcome::Message() const noexcept
{
    return m_message;
}

std::optional<ExecutionOutcome> ValidateExecutionResult(
    const ExecutionOutcome& outcome, const PluginSelection& selected, const PayloadSchema& outputSchema,
    std::string_view expectedInstanceId
)
{
    if (!outcome.IsSucceeded()) {
        return std::nullopt;
    }
    const auto& payload = outcome.Result();
    if (!payload.schemaId.empty() &&
        PayloadSchema{payload.schemaId, payload.schemaVersion, payload.encoding} != outputSchema) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "执行器输出 schema 与登记合同不一致");
    }
    if (const auto& receipt = outcome.Receipt(); receipt) {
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
    if (!outcome.IsSucceeded()) {
        return outcome;
    }
    if (auto failure = ValidateExecutionResult(outcome, selected, outputSchema, instanceId)) {
        return std::move(*failure);
    }
    if (!IsValidUuid(instanceId)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "成功回执缺少有效的算法进程实例");
    }
    const auto message = outcome.Message();
    auto payload = std::move(outcome).TakeResult();
    payload.schemaId = outputSchema.id;
    payload.schemaVersion = outputSchema.version;
    payload.encoding = outputSchema.encoding;
    ExecutionReceipt receipt{
        {selected.pluginId, selected.version, selected.packageDigest}, selected.operation, std::string(instanceId)
    };
    return ExecutionOutcome::Succeeded(std::move(payload), message, std::move(receipt));
}

}  // namespace dcp::execution_contract

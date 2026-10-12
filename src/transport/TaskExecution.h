/** @brief 协议无关的任务输入所有权；算法值合同不依赖本地文件能力。 */
#ifndef DCP_TRANSPORT_TASK_EXECUTION_H
#define DCP_TRANSPORT_TASK_EXECUTION_H

#include <functional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "contracts/ExecutionContract.h"
#include "infra/payload/Payload.h"

namespace dcp {
/** @brief 已完整接收的任务请求；在待执行队列与活动记录之间移动同一份输入。 */
struct TaskRequest
{
    std::string requestId;
    std::string operation;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    payload::Payload input;
};

struct TaskSuccess
{
    PayloadEncoding resultEncoding = PayloadEncoding::kUnspecified;
    payload::Payload result;
    execution_contract::ExecutionReceipt receipt;
};

/** @brief 任务完成拥有全部本地结果；失败分支不拥有成功载荷。 */
struct TaskOutcome
{
    std::variant<TaskSuccess, execution_contract::ExecutionFailure> value;
    std::string message;

    static TaskOutcome Succeeded(
        PayloadEncoding encoding, payload::Payload result, std::string message,
        execution_contract::ExecutionReceipt receipt
    )
    {
        if (ValidatePayloadEncoding(encoding) || execution_contract::ValidateExecutionReceipt(receipt)) {
            throw std::invalid_argument("任务成功必须具有有效输出合同与实际执行回执");
        }
        return {TaskSuccess{encoding, std::move(result), std::move(receipt)}, std::move(message)};
    }
    static TaskOutcome Failed(
        execution_contract::ExecutionCode code, std::string message,
        execution_contract::ExecutionFact fact = execution_contract::ExecutionFact::kMayContinue
    )
    {
        auto checked = execution_contract::ExecutionOutcome::Failed(
            code, {}, {}, std::nullopt, fact == execution_contract::ExecutionFact::kMayContinue
        );
        auto failure = std::get<execution_contract::ExecutionFailure>(std::move(checked.value));
        failure.fact = fact;
        return {std::move(failure), std::move(message)};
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
    void ConfirmNotStarted()
    {
        auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        if (!failure || ExecutionMayContinue()) {
            throw std::invalid_argument("成功或可能继续的任务不能证明未启动");
        }
        failure->fact = execution_contract::ExecutionFact::kNotStarted;
    }
    bool IsSucceeded() const noexcept { return std::holds_alternative<TaskSuccess>(value); }
    execution_contract::ExecutionCode Code() const noexcept
    {
        if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value)) {
            return failure->code;
        }
        return execution_contract::ExecutionCode::kSucceeded;
    }
};
using TaskDone = std::function<void(TaskOutcome)>;

using TaskPayloadReceiverFactory = std::function<
    std::variant<payload::PayloadReceiver, storage::FileFailure>(PayloadEncoding, std::size_t, std::string_view)>;

}  // namespace dcp

#endif

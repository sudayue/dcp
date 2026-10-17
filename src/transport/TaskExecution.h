/** @brief 协议无关的任务输入所有权；算法值合同不依赖本地文件能力。 */
#ifndef DCP_TRANSPORT_TASK_EXECUTION_H
#define DCP_TRANSPORT_TASK_EXECUTION_H

#include <chrono>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "infra/payload/Payload.h"

namespace dcp {
/** @brief 单次请求的关联、正文长度、预算及本地绝对期限。缺失长度与明确空正文分别表达。 */
struct TaskStreamRequest
{
    std::string requestId;
    /// 预期输入长度与输入/结果上限，单位字节；缺失长度不同于明确0。
    std::optional<std::size_t> inputSize;
    std::size_t maxInputSize = 64 * 1024 * 1024;
    std::size_t maxResultSize = 64 * 1024 * 1024;
    std::chrono::steady_clock::time_point deadline;
};
/** @brief 尚待选择的子调用传输上下文；业务作者不填写期限或预算。 */
struct TaskStreamChildRequest
{
    TaskStreamRequest request;
    PluginOperationRef operation;
    execution_contract::ExecutionReference caller;
    std::string controlInstanceId;
};
/** @brief RPC 适配器确认的完整合同；正文不能改变发布、编码或准确执行实例。 */
struct TaskStreamContract
{
    TaskStreamRequest request;
    PluginSelection selection;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    PayloadEncoding outputEncoding = PayloadEncoding::kUnspecified;
    std::string pluginInstanceId;
};

/** @brief 已完整接收的任务请求；在待执行队列与活动记录之间移动同一份输入。 */
struct TaskRequest
{
    std::string requestId;
    std::string operation;
    payload::Payload input;
};

/** @brief 已绑定任务的输入所有权与本地期限；仅在首次发布时投影为线格式。 */
struct BoundExecution
{
    execution_contract::ExecutionAssignment assignment;
    payload::Payload input;
    std::chrono::steady_clock::time_point deadline;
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
        return {execution_contract::ExecutionFailure::Create(code, {}, std::nullopt, fact), std::move(message)};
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
        if (!failure) {
            throw std::invalid_argument("成功或可能继续的任务不能证明未启动");
        }
        failure->ConfirmNotStarted();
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

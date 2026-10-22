/** @brief 执行器候选结果只交付字节；编码与实际回执由 Runtime 建立。 */
#ifndef DCP_PLUGINS_FRAMEWORK_API_EXECUTOR_OUTCOME_H
#define DCP_PLUGINS_FRAMEWORK_API_EXECUTOR_OUTCOME_H

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include "contracts/ExecutionOutcome.h"
#include "infra/memory/MemoryBudget.h"

namespace dcp::plugin {
struct ExecutorSuccess
{
    ExecutorSuccess() = default;
    ExecutorSuccess(memory::MemoryLease lease, std::string bytes)
        : memory(std::move(lease))
        , result(std::move(bytes))
    {
    }
    ExecutorSuccess(ExecutorSuccess&&) noexcept = default;
    ExecutorSuccess& operator=(ExecutorSuccess&& other) noexcept
    {
        if (this != &other) {
            // 先销毁旧正文；短字符串移动赋值本身不会保证释放目标已有的堆缓冲。
            std::string{}.swap(result);
            memory.Reset();
            result = std::move(other.result);
            memory = std::move(other.memory);
        }
        return *this;
    }
    memory::MemoryLease memory;
    std::string result;
};
struct ExecutorOutcome
{
    std::variant<ExecutorSuccess, execution_contract::ExecutionFailure> value;
    std::string message;

    static ExecutorOutcome Succeeded(std::string bytes, std::string message = {})
    {
        return {ExecutorSuccess{{}, std::move(bytes)}, std::move(message)};
    }
    static ExecutorOutcome Failed(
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
    static ExecutorOutcome Rejected(execution_contract::ExecutionCode code, std::string message)
    {
        return {
            execution_contract::ExecutionFailure::Create(
                code, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            ),
            std::move(message)
        };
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
        auto* failure = std::get_if<execution_contract::ExecutionFailure>(&value);
        if (!failure) {
            throw std::invalid_argument("成功结果不能证明未启动");
        }
        failure->ConfirmNotStarted();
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
    std::string TakeResultData() && { return std::move(std::get<ExecutorSuccess>(value).result); }
};
/** @brief 一次候选结果交付；可内联完成，回调和捕获销毁必须在 Runtime 锁外。 */
using ExecutorDone = std::function<void(ExecutorOutcome)>;
}  // namespace dcp::plugin

#endif  // DCP_PLUGINS_FRAMEWORK_API_EXECUTOR_OUTCOME_H

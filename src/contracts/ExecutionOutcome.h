/** @file ExecutionOutcome.h
 * @brief 实际回执、失败事实、拥有正文的结果及交付报告。
 */
#ifndef DCP_CONTRACTS_EXECUTION_OUTCOME_H
#define DCP_CONTRACTS_EXECUTION_OUTCOME_H

#include <dcp/plugin/Workflow.h>

#include "PluginContract.h"

namespace dcp::execution_contract {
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
    friend bool operator==(const TaskDelivered&, const TaskDelivered&) noexcept = default;
};
struct TaskReport
{
    static TaskReport Failed(
        execution_contract::ExecutionCode code, std::string message, std::string diagnostics = {},
        std::optional<int> externalCode = std::nullopt, bool executionMayContinue = false
    );
    void ConfirmNotStarted();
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
    /** @brief 比较完整交付报告，不替代冻结合同、容量或部分匹配规则。 */
    friend bool operator==(const TaskReport&, const TaskReport&) noexcept = default;
};
using TaskReportDone = std::function<void(TaskReport)>;
}  // namespace dcp

#endif  // DCP_CONTRACTS_EXECUTION_OUTCOME_H

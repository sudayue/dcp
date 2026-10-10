/** @brief 测试专用的异步计算结果等待辅助 */
#ifndef DCP_TEST_SUPPORT_ASYNC_EXECUTION_H
#define DCP_TEST_SUPPORT_ASYNC_EXECUTION_H

#include <future>
#include <memory>
#include <type_traits>
#include <utility>

#include "contracts/ExecutionContract.h"

namespace dcp::test {
template <typename TService, typename = void>
struct CalculateOutcome
{
    using Type = execution_contract::ExecutionOutcome;
};
template <typename TService>
struct CalculateOutcome<TService, std::void_t<typename TService::Outcome>>
{
    using Type = typename TService::Outcome;
};

/** @brief 发起计算并返回可观察的完成结果，不建立额外等待线程 */
template <typename TService, typename... TArgs>
std::future<typename CalculateOutcome<TService>::Type> StartCalculate(TService& service, TArgs&&... args)
{
    auto promise = std::make_shared<std::promise<typename CalculateOutcome<TService>::Type>>();
    auto result = promise->get_future();
    service.CalculateAsync(std::forward<TArgs>(args)..., [promise](typename CalculateOutcome<TService>::Type outcome) {
        promise->set_value(std::move(outcome));
    });
    return result;
}

/** @brief 仅供保持既有结果断言；时序测试直接使用 StartCalculate */
template <typename TService, typename... TArgs>
typename CalculateOutcome<TService>::Type Calculate(TService& service, TArgs&&... args)
{
    return StartCalculate(service, std::forward<TArgs>(args)...).get();
}

/** @brief 等待正式拥有输入的执行封装；调用方显式给出本跳期限。 */
template <typename TService, typename... TArgs>
std::future<execution_contract::ExecutionOutcome> StartExecute(TService& service, TArgs&&... args)
{
    auto promise = std::make_shared<std::promise<execution_contract::ExecutionOutcome>>();
    auto future = promise->get_future();
    service.ExecuteAsync(std::forward<TArgs>(args)..., [promise](execution_contract::ExecutionOutcome outcome) {
        promise->set_value(std::move(outcome));
    });
    return future;
}
template <typename TService, typename... TArgs>
execution_contract::ExecutionOutcome Execute(TService& service, TArgs&&... args)
{
    return StartExecute(service, std::forward<TArgs>(args)...).get();
}

/** @brief 适配立即完成的测试替身，生产链路不使用同步包装 */
template <typename TCalculate>
auto InlineExecution(TCalculate calculate)
{
    return [calculate = std::move(calculate)](auto target, auto command, execution_contract::ExecutionDone done) {
        done(calculate(target, command));
    };
}

}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_ASYNC_EXECUTION_H

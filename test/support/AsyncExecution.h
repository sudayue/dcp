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

}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_ASYNC_EXECUTION_H

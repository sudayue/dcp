/** @brief RPC 测试替身按自身冻结合同建立正式回复；不参与生产结果处理。 */
#ifndef DCP_TEST_SUPPORT_EXECUTION_RESULT_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_EXECUTION_RESULT_TEST_SUPPORT_H
#include "plugins/framework/ExecutorOutcome.h"
namespace dcp::test {
inline execution_contract::ExecutionOutcome CompleteExecutorResult(
    plugin::ExecutorOutcome candidate, const PluginSelection& selected, const PayloadSchema& output,
    const std::string& instanceId
)
{
    if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&candidate.value)) {
        return {*failure, std::move(candidate.message)};
    }
    auto message = std::move(candidate.message);
    auto payload = std::move(candidate).TakeResult();
    if (payload.Schema().id.empty()) {
        payload.SetInlineSchema(output);
    }
    return execution_contract::ExecutionOutcome::Succeeded(
        std::move(payload), std::move(message), {selected.release, selected.operation, instanceId}
    );
}
inline execution_contract::ExecutionOutcome Succeeded(std::string bytes, std::string message = {})
{
    return execution_contract::ExecutionOutcome::Succeeded(
        {"test.output", 1, execution_contract::PayloadEncoding::kJson, std::move(bytes)}, std::move(message),
        {{"test.plugin", "1.0", std::string(64, 'a')}, "test.execute", "11111111-1111-4111-8111-111111111111"}
    );
}
}  // namespace dcp::test
#endif

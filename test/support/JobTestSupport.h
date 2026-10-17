/** @brief Job 消费者验证使用的精确发布和二进制执行合同。 */
#ifndef DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H

#include <string>
#include <utility>

#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/PluginContract.h"
#include "platform/job/TaskTypes.h"

namespace dcp::test {
inline PluginDefinition MakeJobDescriptor()
{
    PluginDefinition descriptor;
    descriptor.release.pluginId = "test.binary";
    descriptor.displayName = "二进制作业验证";
    descriptor.release.version = "1.0";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.operations = {
        {"binary.copy", execution_contract::PayloadEncoding::kProtobuf, execution_contract::PayloadEncoding::kProtobuf}
    };
    descriptor.limits.maxInputSize = 1024;
    descriptor.limits.maxResultSize = 1024;
    return descriptor;
}
inline dcp::PreparedRootCall MakeJobInvocation(std::string bytes = "input", std::size_t budget = 32)
{
    const auto descriptor = MakeJobDescriptor();
    PreparedRootCall value;
    value.requestId = "request-1";
    value.inputData = std::move(bytes);
    value.selected = {
        std::make_shared<const PluginReleaseSnapshot>(
            PluginReleaseSnapshot{{descriptor.release.pluginId, descriptor.release}}
        ),
        {descriptor.release, "binary.copy"},
        descriptor.operations.front(),
        budget
    };
    value.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    return value;
}
inline execution_contract::ExecutionOutcome MakeJobResult(std::string bytes = "result")
{
    const auto invocation = MakeJobInvocation();
    execution_contract::ExecutionReceipt receipt{
        invocation.selected.selection.release, invocation.selected.selection.operation,
        "00000000-0000-4000-8000-000000000001"
    };
    return execution_contract::ExecutionOutcome::Succeeded(
        execution_contract::PayloadEncoding::kProtobuf, std::move(bytes), {}, std::move(receipt)
    );
}
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H

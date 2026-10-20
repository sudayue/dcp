/** @brief Job 消费者验证使用的精确发布和二进制执行合同。 */
#ifndef DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H

#include <string>
#include <utility>

#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/PluginRegistration.h"
#include "platform/job/JobTypes.h"

namespace dcp::test {
inline PluginAdvertisement MakeJobDescriptor()
{
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = "test.binary";
    descriptor.displayName = "二进制作业验证";
    descriptor.contract.release.version = "1.0";
    descriptor.contract.operations = {
        {"binary.copy", execution_contract::PayloadEncoding::kProtobuf, execution_contract::PayloadEncoding::kProtobuf}
    };
    descriptor.publishedLimits.maxInputBytes = 1024;
    descriptor.publishedLimits.maxResultBytes = 1024;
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
            PluginReleaseSnapshot{{descriptor.contract.release.pluginId, descriptor.contract.release}}
        ),
        {descriptor.contract.release, "binary.copy"},
        descriptor.contract.operations.front(),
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

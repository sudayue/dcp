/** @brief Job 消费者验证使用的精确发布和二进制执行合同。 */
#ifndef DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H

#include <string>
#include <utility>

#include "PluginRegistrationTestSupport.h"
#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/PluginRegistration.h"
#include "platform/job/JobTypes.h"

namespace dcp::test {
inline PluginAdvertisement MakeJobDescriptor()
{
    auto limits = kTestPublishedLimits;
    limits.maxInputBytes = 1024;
    limits.maxResultBytes = 1024;
    return MakePublication(
        {"test.binary", "1.0"}, "二进制作业验证",
        {{"binary.copy", execution_contract::PayloadEncoding::kProtobuf, execution_contract::PayloadEncoding::kProtobuf}
        },
        limits
    );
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
    const auto descriptor = MakeJobDescriptor();
    execution_contract::ExecutionReceipt receipt{
        descriptor.contract.release, descriptor.contract.operations.front().name, "00000000-0000-4000-8000-000000000001"
    };
    return execution_contract::ExecutionOutcome::Succeeded(
        execution_contract::PayloadEncoding::kProtobuf, std::move(bytes), {}, std::move(receipt)
    );
}
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H

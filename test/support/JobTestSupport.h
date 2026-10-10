/** @brief Job 消费者验证使用的精确发布和二进制执行合同。 */
#ifndef DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H

#include <string>
#include <utility>

#include "contracts/ExecutionContract.h"
#include "contracts/PluginContract.h"
#include "platform/node/PluginPublication.h"

namespace dcp::test {
inline PluginPublication MakeJobDescriptor()
{
    PluginPublication descriptor;
    descriptor.release.pluginId = "test.binary";
    descriptor.metadata.displayName = "二进制作业验证";
    descriptor.release.version = "1.0";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.operations = {
        {"binary.copy",
         {"binary.input", 1, execution_contract::PayloadEncoding::kProtobuf},
         {"binary.result", 1, execution_contract::PayloadEncoding::kProtobuf}}
    };
    descriptor.limits.maxInputBytes = 1024;
    descriptor.limits.maxResultBytes = 1024;
    return descriptor;
}
inline execution_contract::ExecutionCall MakeJobInvocation(std::string bytes = "input", std::size_t budget = 32)
{
    const auto descriptor = MakeJobDescriptor();
    execution_contract::ExecutionCall value;
    value.target = {descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest};
    value.request = {
        "request-1",
        "binary.copy",
        {"binary.input", 1, execution_contract::PayloadEncoding::kProtobuf, std::move(bytes)}
    };
    value.maxResultBytes = budget;
    return value;
}
inline execution_contract::ExecutionOutcome MakeJobResult(std::string bytes = "result")
{
    const auto invocation = MakeJobInvocation();
    execution_contract::ExecutionReceipt receipt{
        invocation.target, invocation.request.operation, "00000000-0000-4000-8000-000000000001"
    };
    return execution_contract::ExecutionOutcome::Succeeded(
        {"binary.result", 1, execution_contract::PayloadEncoding::kProtobuf, std::move(bytes)}, {}, std::move(receipt)
    );
}
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_JOB_TEST_SUPPORT_H

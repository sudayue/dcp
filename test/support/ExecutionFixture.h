/** @brief 统一执行合同的测试输入；只表达可复用业务值，不引入运行时旁路。 */
#ifndef DCP_TEST_SUPPORT_EXECUTION_FIXTURE_H
#define DCP_TEST_SUPPORT_EXECUTION_FIXTURE_H

#include <string>
#include <utility>

#include "contracts/ExecutionContract.h"
#include "platform/node/PluginPublication.h"

namespace dcp::test {
inline const std::string kTestInstanceId = "00000000-0000-4000-8000-000000000007";
inline const std::string kReplacementInstanceId = "00000000-0000-4000-8000-000000000008";
inline PluginPublication TestDescriptor(std::string pluginId = "test.echo")
{
    PluginPublication descriptor;
    descriptor.release.pluginId = std::move(pluginId);
    descriptor.metadata.displayName = "测试计算";
    descriptor.release.version = "1.0";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.operations = {
        {"echo.copy",
         {"echo.input", 1, execution_contract::PayloadEncoding::kProtobuf},
         {"echo.output", 1, execution_contract::PayloadEncoding::kProtobuf}}
    };
    return descriptor;
}
inline execution_contract::BoundExecution TestInvocation(std::string data = "{}", std::string pluginId = "test.echo")
{
    const auto descriptor = TestDescriptor(std::move(pluginId));
    execution_contract::BoundExecution invocation;
    invocation.target = {descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest};
    invocation.request = {
        "test-request", "echo.copy", {"echo.input", 1, execution_contract::PayloadEncoding::kProtobuf, std::move(data)}
    };
    return invocation;
}
inline PluginSelection TestSelection(std::string pluginId = "test.echo")
{
    return execution_contract::MakePluginSelection(TestInvocation({}, std::move(pluginId)));
}
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_EXECUTION_FIXTURE_H

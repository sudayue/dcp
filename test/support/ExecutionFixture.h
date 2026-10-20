/** @brief 统一执行合同的测试输入；只表达可复用业务值，不引入运行时旁路。 */
#ifndef DCP_TEST_SUPPORT_EXECUTION_FIXTURE_H
#define DCP_TEST_SUPPORT_EXECUTION_FIXTURE_H

#include <string>
#include <utility>

#include "contracts/ExecutionCall.h"
#include "contracts/PluginRegistration.h"
#include "transport/TaskExecution.h"

namespace dcp::test {
inline const std::string kTestInstanceId = "00000000-0000-4000-8000-000000000007";
inline const std::string kReplacementInstanceId = "00000000-0000-4000-8000-000000000008";
inline PluginAdvertisement TestDescriptor(std::string pluginId = "test.echo")
{
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = std::move(pluginId);
    descriptor.displayName = "测试计算";
    descriptor.contract.release.version = "1.0";
    descriptor.contract.operations = {
        {"echo.copy", execution_contract::PayloadEncoding::kProtobuf, execution_contract::PayloadEncoding::kProtobuf}
    };
    return descriptor;
}
inline dcp::BoundExecution TestInvocation(std::string data = "{}", std::string pluginId = "test.echo")
{
    const auto descriptor = TestDescriptor(std::move(pluginId));
    BoundExecution invocation;
    invocation.assignment.selection = {descriptor.contract.release, "echo.copy"};
    invocation.assignment.requestId = "test-request";
    invocation.input = payload::Payload(std::move(data));
    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    return invocation;
}
inline PluginSelection TestSelection(std::string pluginId = "test.echo")
{
    return {TestDescriptor(std::move(pluginId)).contract.release, "echo.copy"};
}
}  // namespace dcp::test
#endif  // DCP_TEST_SUPPORT_EXECUTION_FIXTURE_H

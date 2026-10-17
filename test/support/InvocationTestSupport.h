/** @brief 新任务值与独立载荷副本的测试构造；所有执行仍走正式接纳入口。 */
#ifndef DCP_TEST_SUPPORT_INVOCATION_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_INVOCATION_TEST_SUPPORT_H
#include <stdexcept>

#include "transport/TaskExecution.h"
#include "transport/TaskStream.h"
namespace dcp::test {
inline std::string PayloadBytes(const payload::Payload& input)
{
    std::string bytes(input.ByteSize(), '\0');
    std::size_t read = 0;
    std::string error;
    if (!input.Read(0, bytes.data(), bytes.size(), read, error) || read != bytes.size()) {
        throw std::runtime_error("测试读取载荷失败：" + error);
    }
    return bytes;
}
inline BoundExecution CloneInvocation(const BoundExecution& value)
{
    return {value.assignment, payload::Payload(PayloadBytes(value.input)), value.deadline};
}
inline execution_contract::ExecutionRequest CloneRequest(const execution_contract::ExecutionRequest& value)
{
    return {value.requestId, value.operation, value.inputData};
}
struct ChildInput
{
    TaskStreamChildRequest metadata;
    payload::Payload input;
};
inline ChildInput Child(BoundExecution value)
{
    ChildInput child;
    child.metadata.operation = {value.assignment.selection.release.pluginId, value.assignment.selection.operation};
    child.metadata.request = {
        value.assignment.requestId, value.input.ByteSize(), std::max<std::size_t>(1, value.input.ByteSize()),
        value.assignment.maxResultSize, value.deadline
    };
    child.metadata.caller = {
        value.assignment.binding.taskId, value.assignment.binding.pluginInstanceId,
        value.assignment.binding.nodeInstanceId
    };
    child.metadata.controlInstanceId = value.assignment.binding.controlInstanceId;
    child.input = std::move(value.input);
    return child;
}
inline execution_contract::ExecutionAssignment Assignment(const BoundExecution& value)
{
    return value.assignment;
}
template <typename TService>
auto ConfirmBinding(TService& service, execution_contract::ExecutionAssignment& metadata, std::size_t inputSize)
{
    metadata.inputSize = inputSize;
    auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    return service.ConfirmTaskBinding(metadata, deadline);
}
inline execution_contract::ExecutionRequest AlgorithmRequest(BoundExecution value)
{
    return {value.assignment.requestId, value.assignment.selection.operation, PayloadBytes(value.input)};
}
}  // namespace dcp::test
#endif

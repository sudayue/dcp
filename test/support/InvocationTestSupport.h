/** @brief 测试重复发送使用独立输入副本，不复制消费权或生产完成责任。 */
#ifndef DCP_TEST_SUPPORT_INVOCATION_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_INVOCATION_TEST_SUPPORT_H

#include <type_traits>

#include "contracts/ExecutionContract.h"

namespace dcp::test {
inline execution_contract::ExecutionPayload ClonePayload(const execution_contract::ExecutionPayload& payload)
{
    if (payload.Reference()) {
        return payload.MakeReadOnlyReference();
    }
    return {payload.Schema(), payload.InlineData()};
}
template <typename TInvocation>
TInvocation CloneInvocation(const TInvocation& value)
{
    TInvocation clone;
    clone.target = value.target;
    clone.request = {value.request.requestId, value.request.operation, ClonePayload(value.request.input)};
    clone.remainingTimeoutMs = value.remainingTimeoutMs;
    clone.maxResultBytes = value.maxResultBytes;
    if constexpr (std::is_same_v<TInvocation, execution_contract::BoundExecution>) {
        clone.binding = value.binding;
        clone.requesterInstanceId = value.requesterInstanceId;
    } else if constexpr (std::is_same_v<TInvocation, execution_contract::ChildInvocation>) {
        clone.callerTaskId = value.callerTaskId;
        clone.expectedNodeInstanceId = value.expectedNodeInstanceId;
        clone.expectedControlInstanceId = value.expectedControlInstanceId;
        clone.requesterInstanceId = value.requesterInstanceId;
        clone.callerPluginInstanceId = value.callerPluginInstanceId;
    }
    return clone;
}
inline execution_contract::ExecutionRequest CloneRequest(const execution_contract::ExecutionRequest& value)
{
    return {value.requestId, value.operation, ClonePayload(value.input)};
}
template <typename TInvocation>
execution_contract::ExecutionCall Call(TInvocation value)
{
    return {std::move(value.target), std::move(value.request), value.remainingTimeoutMs, value.maxResultBytes};
}
template <typename TInvocation>
execution_contract::ChildInvocation Child(TInvocation value)
{
    execution_contract::ChildInvocation child;
    child.target = std::move(value.target);
    child.request = std::move(value.request);
    child.remainingTimeoutMs = value.remainingTimeoutMs;
    child.maxResultBytes = value.maxResultBytes;
    if constexpr (std::is_same_v<TInvocation, execution_contract::BoundExecution>) {
        child.callerTaskId = value.binding.taskId;
        child.expectedNodeInstanceId = value.binding.nodeInstanceId;
        child.expectedControlInstanceId = value.binding.controlInstanceId;
        child.callerPluginInstanceId = value.binding.pluginInstanceId;
        child.requesterInstanceId = value.requesterInstanceId;
    }
    return child;
}
inline execution_contract::ExecutionAuthorization Authorization(const execution_contract::BoundExecution& value)
{
    return {
        execution_contract::MakePluginSelection(value),
        value.binding,
        value.request.requestId,
        value.remainingTimeoutMs,
        value.maxResultBytes,
        value.request.input.ByteSize(),
        value.requesterInstanceId
    };
}
template <typename TService>
auto Authorize(TService& service, execution_contract::ExecutionAuthorization& metadata, std::size_t inputBytes)
{
    metadata.inputBytes = inputBytes;
    return service.AuthorizeExecution(metadata);
}
}  // namespace dcp::test
#endif

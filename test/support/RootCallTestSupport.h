/** @brief 精确调用测试在准入前显式取得平台冻结上下文；生产 HTTP 使用 PrepareRoot。 */
#ifndef DCP_TEST_SUPPORT_ROOT_CALL_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_ROOT_CALL_TEST_SUPPORT_H
#include <chrono>

#include "InvocationTestSupport.h"
#include "contracts/ExecutionCall.h"
#include "platform/job/JobTypes.h"
#include "platform/node/NodeService.h"
namespace dcp::test {
inline PreparedRootCall CloneInvocation(const PreparedRootCall& value)
{
    PreparedRootCall clone;
    clone.requestId = value.requestId;
    clone.inputData = value.inputData;
    clone.selected = value.selected;
    clone.deadline = value.deadline;
    return clone;
}
inline PreparedRootCall Call(BoundExecution value)
{
    PreparedRootCall call;
    call.requestId = value.assignment.requestId;
    call.inputData = PayloadBytes(value.input);
    call.selected.selection = value.assignment.selection;
    call.selected.selectedOutputEncoding = value.assignment.selectedOutputEncoding;
    call.selected.operation.name = value.assignment.selection.operation;
    call.selected.maxResultSize = 64 * 1024 * 1024;  // 测试根结果存储预留，未向插件发送。
    call.deadline = value.deadline;
    return call;
}
inline PreparedRootCall Call(PreparedRootCall value)
{
    return value;
}
inline ChildInput Child(PreparedRootCall value)
{
    BoundExecution bound{
        {value.selected.selection, {}, value.requestId}, payload::Payload(std::move(value.inputData)), value.deadline
    };
    return Child(std::move(bound));
}
inline PreparedRootCall PrepareRootCall(
    NodeService& nodes, const dcp::PreparedRootCall& call, std::chrono::steady_clock::time_point deadline
)
{
    auto prepared = CloneInvocation(call);
    const auto admission = nodes.CheckAdmission(call.selected.selection, call.inputData.size());
    if (const auto* operation = std::get_if<PluginOperation>(&admission)) {
        prepared.selected.operation = *operation;
        prepared.selected.selectedOutputEncoding =
            ResolveOutputEncoding(*operation, prepared.selected.selectedOutputEncoding).value();
    }
    prepared.selected.releases = nodes.FreezeReleases();
    prepared.deadline = deadline;
    return prepared;
}
}  // namespace dcp::test
#endif

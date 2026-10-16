/** @brief 精确调用测试在准入前显式取得平台冻结上下文；生产 HTTP 使用 PreparePublicRoot。 */
#ifndef DCP_TEST_SUPPORT_ROOT_CALL_TEST_SUPPORT_H
#define DCP_TEST_SUPPORT_ROOT_CALL_TEST_SUPPORT_H
#include <chrono>

#include "InvocationTestSupport.h"
#include "contracts/ExecutionCall.h"
#include "platform/job/TaskTypes.h"
#include "platform/node/NodeService.h"
namespace dcp::test {
inline PreparedRootCall PrepareRootCall(
    NodeService& nodes, const execution_contract::ExecutionCall& call, std::chrono::steady_clock::time_point deadline
)
{
    const auto admission =
        nodes.CheckAdmission({call.target, call.request.operation}, call.request.inputData.size(), call.maxResultSize);
    PluginOperation operation;
    if (const auto* found = std::get_if<PluginOperation>(&admission)) {
        operation = *found;
    }
    return {
        CloneInvocation(call),
        {nodes.FreezeReleases(), {call.target, call.request.operation}, operation, call.maxResultSize},
        deadline
    };
}
}  // namespace dcp::test
#endif

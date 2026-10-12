#ifndef DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H
#define DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include "node/NodeTypes.h"
#include "platform/job/TaskInvocationRpcSupport.h"
#include "task_control_v8.pb.h"
#include "transport/TaskStream.h"

namespace dcp {
class TaskCoordinator;
class TaskControlRpc final : public task::v8::TaskControlService
{
public:
    using Dispatch = TaskRelay::Dispatch;
    using PrepareDispatch = std::function<std::variant<Dispatch, TaskReport>(
        const NodeDispatchTarget&, execution_contract::ExecutionAuthorization, std::chrono::steady_clock::time_point
    )>;
    TaskControlRpc(
        TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputBytes,
        PrepareDispatch prepareDispatch = {}
    );
    /** @brief 正文前完成父校验及子任务绑定，正文和结果逐块中转给直接调用者。 */
    void InvokeChildStream(
        google::protobuf::RpcController* controller, const task_stream::v8::TaskStreamOpenRequest* request,
        task_stream::v8::TaskStreamOpenResponse* response, google::protobuf::Closure* done
    ) override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    /** @brief 同进程子调用复用父校验和任务绑定，无本机控制 RPC，也无正文缓存。 */
    std::variant<Dispatch, TaskReport> PrepareChildStream(
        execution_contract::ChildCallMetadata metadata, TaskStreamContext& context
    );
    void AuthorizeExecution(
        google::protobuf::RpcController* controller, const task::v8::AuthorizeExecutionRequest* request,
        task::v8::AuthorizeExecutionResponse* response, google::protobuf::Closure* done
    ) override;
    void InvokeChild(
        google::protobuf::RpcController* controller, const task::v8::InvokeChildRequest* request,
        task::v8::InvokeChildResponse* response, google::protobuf::Closure* done
    ) override;

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v8::ExecutionStateReport* request,
        execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const task::v8::CancelChildRequest* request,
        execution::v8::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    TaskCoordinator& m_tasks;
    std::string m_controlInstanceId;
    task_rpc::TaskInvocationRpcSupport m_invocationRpc;
    std::size_t m_maxInputBytes;
    PrepareDispatch m_prepareDispatch;
    TaskRelay m_relay;
};
}  // namespace dcp
#endif

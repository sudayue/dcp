#ifndef DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H
#define DCP_PLATFORM_JOB_TASK_CONTROL_RPC_H

#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <variant>

#include "contracts/ExecutionCall.h"
#include "node/NodeTypes.h"
#include "platform/job/TaskInvocationRpcSupport.h"
#include "task_control_v10.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskStream.h"
#include "workflow.pb.h"

namespace brpc {
class Server;
}
namespace dcp {
class TaskCoordinator;
class TaskControlRpc final : public task::v10::TaskControlService,
                             public workflow::v10::WorkflowService,
                             public execution::v10::ExecutionReportService
{
public:
    /** @brief 注册功能服务，Server 不接管对象；combined 的共享功能由装配层统一注册。 */
    bool RegisterServices(brpc::Server& server, bool registerSharedTaskServices = true);
    using Dispatch = TaskRelay::Dispatch;
    using PrepareDispatch = std::function<std::variant<Dispatch, TaskReport>(
        const NodeDispatchTarget&, execution_contract::ExecutionAuthorization, TaskStreamContract
    )>;
    TaskControlRpc(
        TaskCoordinator& tasks, std::string controlInstanceId, std::size_t maxInputSize,
        PrepareDispatch prepareDispatch = {}
    );
    /** @brief 正文前完成父校验及子任务绑定，正文和结果逐块中转给直接调用者。 */
    void InvokeChildStream(
        google::protobuf::RpcController* controller, const workflow::v10::ChildTaskHeader* request,
        workflow::v10::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    /** @brief 同进程子调用复用父校验和任务绑定，无本机控制 RPC，也无正文缓存。 */
    std::variant<Dispatch, TaskReport> PrepareChildStream(
        execution_contract::ChildCallMetadata metadata, TaskStreamChildRequest child
    );
    void ConfirmTaskBinding(
        google::protobuf::RpcController* controller, const task::v10::BoundTaskHeader* request,
        task::v10::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override;

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v10::ExecutionStateReport* request,
        execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const workflow::v10::CancelChildRequest* request,
        execution::v10::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    TaskCoordinator& m_tasks;
    std::string m_controlInstanceId;
    task_rpc::TaskInvocationRpcSupport m_invocationRpc;
    std::size_t m_maxInputSize;
    PrepareDispatch m_prepareDispatch;
    TaskRelay m_relay;
};
}  // namespace dcp
#endif

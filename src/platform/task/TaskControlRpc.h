#ifndef DCP_PLATFORM_TASK_TASK_CONTROL_RPC_H
#define DCP_PLATFORM_TASK_TASK_CONTROL_RPC_H

#include <cstddef>
#include <string>

#include "task_control_v12.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/TaskStream.h"
#include "workflow.pb.h"

namespace brpc {
class Server;
}
namespace dcp {
class TaskCoordinator;
class TaskPublication;
class TaskControlRpc final : public task::v12::TaskControlService,
                             public workflow::v12::WorkflowService,
                             public execution::v12::ExecutionReportService
{
public:
    /** @brief 注册功能服务，Server 不接管对象；combined 的共享功能由装配层统一注册。 */
    bool RegisterServices(brpc::Server& server, bool registerSharedTaskServices = true);
    /** @brief 借用协调器和发布入口至全部 RPC 及流尾部结束；控制实例不是 UUID 时抛出 invalid_argument。 */
    TaskControlRpc(
        TaskCoordinator& tasks, TaskPublication& publication, std::string controlInstanceId, std::size_t maxInputSize
    );
    /** @brief 正文前完成父校验及子任务绑定，正文和结果逐块中转给直接调用者。 */
    void InvokeChildStream(
        google::protobuf::RpcController* controller, const workflow::v12::ChildTaskHeader* request,
        workflow::v12::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override;
    void CloseStreams();
    bool WaitStreamsDrained(std::chrono::milliseconds timeout);
    /** @brief 校验元数据及控制实例后同步确认冻结绑定，按原期限或任务树期限中较早者回复。
     * 返回前运行 done；协议或业务异常由 controller 报告，借用资源不越过本次调用。
     */
    void ConfirmTaskBinding(
        google::protobuf::RpcController* controller, const task::v12::TaskAssignment* request,
        task::v12::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override;

private:
    void ReportExecutionState(
        google::protobuf::RpcController* controller, const execution::v12::ExecutionStateReport* request,
        execution::v12::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;
    void CancelChild(
        google::protobuf::RpcController* controller, const workflow::v12::CancelChildRequest* request,
        execution::v12::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override;

    TaskCoordinator& m_tasks;
    TaskPublication& m_publication;
    std::string m_controlInstanceId;
    std::size_t m_maxInputSize;
    TaskRelay m_relay;
};
}  // namespace dcp
#endif

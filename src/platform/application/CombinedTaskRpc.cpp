#include "CombinedTaskRpc.h"

#include <stdexcept>
#include <utility>

#include <brpc/server.h>

#include "dcp/ProtocolNamespaces.h"
#include "infra/log/Log.h"
#include "task_lifecycle.pb.h"
#include "workflow.pb.h"

namespace dcp {
namespace {
/** @brief combined 共享的 Workflow 协议入口，只按本跳来源选择正式角色适配器。
 * 控制和执行能力都实现同一 WorkflowService，不能在同一个 Server 重复注册这个服务描述符。
 * requester_instance_id 是本跳直接发起者，caller_* 保留执行父任务的节点/插件身份。
 * 本类不认证请求或建立任务绑定；身份、权限、输入及完成权仍由选中的适配器处理。
 * 单继承仅实现 protobuf 要求的协议接口；两个共享服务的所有权由 CombinedTaskRpc 组合。
 */
class SharedWorkflowRpc final : public rpc::workflow::WorkflowService
{
public:
    SharedWorkflowRpc(TaskRpcHandlers control, TaskRpcHandlers execution)
        : m_controlWorkflow(control.workflow)
        , m_pluginWorkflow(execution.workflow)
    {
    }

    void InvokeChildStream(
        google::protobuf::RpcController* controller, const rpc::workflow::ChildTaskHeader* request,
        rpc::workflow::ChildTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        // 节点验证插件父任务后转发到控制端，本跳 requester 已换成父节点 UUID，应进入控制任务树。
        // 插件直接调用本机节点时 requester 是插件 UUID，应先进入执行端验证；空请求也交由其边界处理。
        if (request && request->requester_instance_id() == request->caller_node_instance_id()) {
            m_controlWorkflow.InvokeChildStream(controller, request, response, done);
            return;
        }
        m_pluginWorkflow.InvokeChildStream(controller, request, response, done);
    }

    void CancelChild(
        google::protobuf::RpcController* controller, const rpc::workflow::CancelChildRequest* request,
        rpc::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        // CancelChild 没有 caller_node 字段，以 requester 是否为父插件区分本机插件入口和控制入口。
        // 不匹配只决定交给控制适配器，并不说明来源合法；它仍须核对准确的父节点/父插件绑定。
        if (request && request->requester_instance_id() == request->caller_plugin_instance_id()) {
            m_pluginWorkflow.CancelChild(controller, request, response, done);
            return;
        }
        m_controlWorkflow.CancelChild(controller, request, response, done);
    }

private:
    rpc::workflow::WorkflowService& m_controlWorkflow;
    rpc::workflow::WorkflowService& m_pluginWorkflow;
};

/** @brief combined 共享的退出报告入口，根据本机拥有的准确任务来源选择适配器。
 * 本机插件报告与其他执行节点提交的报告共用线上服务描述符。
 * combined 的本机执行向控制任务树报告时使用已绑定的本地端口，不绕回共享 RPC。
 * 两端的报告校验与状态迁移不同，本类只路由，不合并其业务状态或完成权。
 */
class SharedExecutionReportRpc final : public rpc::execution::ExecutionReportService
{
public:
    SharedExecutionReportRpc(
        TaskRpcHandlers control, TaskRpcHandlers execution, CombinedTaskRpc::ReportOwnership ownsReport
    )
        : m_controlReports(control.reports)
        , m_pluginReports(execution.reports)
        , m_ownsReport(std::move(ownsReport))
    {
    }

    void ReportExecutionState(
        google::protobuf::RpcController* controller, const rpc::execution::ExecutionStateReport* request,
        rpc::execution::ExecutionControlResponse* response, google::protobuf::Closure* done
    ) override
    {
        // taskId 与 reporter 插件 UUID 必须同时匹配本机活动任务或已回收报告的幂等记录。
        // 不能只根据接收端 endpoint 或任务编号判断，还须匹配报告插件实例，隔离同端点的实例替换。
        if (request && m_ownsReport(request->state().task_id(), request->reporter_instance_id())) {
            m_pluginReports.ReportExecutionState(controller, request, response, done);
            return;
        }
        // 其余交给控制端核对绑定：通常是节点报告，也可能是本机幂等记录回收后的插件迟到退出报告。
        m_controlReports.ReportExecutionState(controller, request, response, done);
    }

private:
    rpc::execution::ExecutionReportService& m_controlReports;
    rpc::execution::ExecutionReportService& m_pluginReports;
    CombinedTaskRpc::ReportOwnership m_ownsReport;
};

}  // namespace

/** @brief 拥有两个独立共享协议适配器，使 Workflow 与退出报告各自注册一次。
 * 适配器借用角色能力，Server 又借用适配器；成功排空后必须依次销毁 Server、适配器和角色能力。
 */
struct CombinedTaskRpc::Services final
{
public:
    Services(TaskRpcHandlers control, TaskRpcHandlers execution, ReportOwnership ownsReport)
        : m_workflow(control, execution)
        , m_reports(control, execution, std::move(ownsReport))
    {
    }

    /** @brief 注册共享服务但不交出所有权；失败抛异常，由整代保留已登记服务并统一回滚。 */
    void RegisterServices(brpc::Server& server)
    {
        // 第二项注册失败时第一项可能已被 Server 借用，不能在这里销毁或替换任何适配器。
        auto result = server.AddService(&m_workflow, brpc::SERVER_DOESNT_OWN_SERVICE);
        if (result != 0) {
            ERRLOG("WorkflowService 服务注册失败, result: %d", result);
            throw std::runtime_error("Platform combined 共享任务服务注册失败");
        }
        result = server.AddService(&m_reports, brpc::SERVER_DOESNT_OWN_SERVICE);
        if (result != 0) {
            ERRLOG("ExecutionReportService 服务注册失败, result: %d", result);
            throw std::runtime_error("Platform combined 共享任务服务注册失败");
        }
    }

private:
    SharedWorkflowRpc m_workflow;
    SharedExecutionReportRpc m_reports;
};

CombinedTaskRpc::CombinedTaskRpc(TaskRpcHandlers control, TaskRpcHandlers execution, ReportOwnership ownsReport)
    : m_services(std::make_unique<Services>(control, execution, std::move(ownsReport)))
{
}
CombinedTaskRpc::~CombinedTaskRpc() = default;
void CombinedTaskRpc::RegisterServices(brpc::Server& server)
{
    m_services->RegisterServices(server);
}
}  // namespace dcp

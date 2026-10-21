/** @brief combined共享协议服务的唯一实现所有者；字段路由留在本适配边界。 */
#ifndef DCP_PLATFORM_APPLICATION_COMBINED_TASK_RPC_H
#define DCP_PLATFORM_APPLICATION_COMBINED_TASK_RPC_H

#include <functional>
#include <memory>
#include <string>

namespace brpc {
class Server;
}
namespace dcp {
namespace workflow::v13 {
class WorkflowService;
}
namespace execution::v13 {
class ExecutionReportService;
}
/** @brief 借用同一角色的两个协议处理器，不转移服务所有权。 */
struct TaskRpcHandlers
{
    workflow::v13::WorkflowService& workflow;
    execution::v13::ExecutionReportService& reports;
};
class CombinedTaskRpc final
{
public:
    using ReportOwnership = std::function<bool(const std::string&, const std::string&)>;
    /** @brief 处理器与归属查询覆盖Server及回调排空；查询只选择入口，不替代业务权限校验。 */
    CombinedTaskRpc(TaskRpcHandlers control, TaskRpcHandlers execution, ReportOwnership ownsReport);
    ~CombinedTaskRpc();
    /** @brief 每个描述符只注册一次，Server借用实现；部分失败仍由整代保持本对象。 */
    void RegisterServices(brpc::Server& server);

private:
    struct Services;
    std::unique_ptr<Services> m_services;
};
}  // namespace dcp
#endif  // DCP_PLATFORM_APPLICATION_COMBINED_TASK_RPC_H

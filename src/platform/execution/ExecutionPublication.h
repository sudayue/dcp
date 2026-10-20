/** @brief 本机执行向准确插件交付的正式入口；不包含入站RPC类型。 */
#ifndef DCP_PLATFORM_EXECUTION_EXECUTION_PUBLICATION_H
#define DCP_PLATFORM_EXECUTION_EXECUTION_PUBLICATION_H

#include <atomic>
#include <chrono>
#include <cstddef>
#include <memory>
#include <variant>

#include "NodeExecutionService.h"
#include "transport/TaskStream.h"

namespace brpc {
class Channel;
}
namespace dcp {
/** @brief 维护节点就绪事实、一次投递权、准确插件通道及通信捕获。
 * 借用任务服务至所有输入、结果和取消捕获真实退出；关闭就绪不代表任务或通信已经排空。
 */
class ExecutionPublication final
{
public:
    explicit ExecutionPublication(NodeExecutionService& tasks);
    void SetReady(bool ready) noexcept;
    bool IsReady() const noexcept;
    void ExecuteLocal(
        BoundExecution execution, TaskStream& streams, TaskPayloadReceiverFactory receiveResult, TaskDone done
    );
    std::variant<TaskStreamContract, TaskReport> ExecuteRelay(
        execution_contract::ExecutionAssignment metadata, TaskRelay::Session& relay, TaskStreamContract contract
    );
    /** @brief 本地及RPC入口共同接纳准确任务；返回记录延续执行和交付责任。 */
    std::variant<std::shared_ptr<NodeExecutionService::Task>, TaskReport> PrepareTask(
        execution_contract::ExecutionAssignment metadata, std::size_t inputSize,
        std::chrono::steady_clock::time_point deadline
    );
    /** @brief 在尚未开放正文的中转上安装完整责任后交付；成功不刷新原绝对期限。
     * 入站适配器先接纳中转，再调用本入口；记录与中转回调共同覆盖实际通信尾部。
     */
    std::variant<TaskStreamContract, TaskReport> OpenTask(
        const std::shared_ptr<NodeExecutionService::Task>& task, TaskRelay::Session& relay, TaskStreamContract contract
    );

private:
    static std::shared_ptr<brpc::Channel> CreateChannel(const std::string& endpoint, const std::string& instanceId);
    NodeExecutionService& m_tasks;
    std::atomic<bool> m_ready{false};
};
}  // namespace dcp
#endif  // DCP_PLATFORM_EXECUTION_EXECUTION_PUBLICATION_H

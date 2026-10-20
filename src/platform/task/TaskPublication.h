/** @brief 控制任务向准确节点交付的正式行为及通信资源所有者。 */
#ifndef DCP_PLATFORM_TASK_TASK_PUBLICATION_H
#define DCP_PLATFORM_TASK_TASK_PUBLICATION_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <variant>

#include "NodeExecutionClient.h"
#include "execution/ExecutionControlClient.h"
#include "node/NodeTypes.h"
#include "transport/TaskStream.h"

namespace dcp {
class NodeService;
class TaskCoordinator;

/** @brief 同代本机执行的完整借用端口；三个端口须同时存在或同时为空。 */
struct LocalTaskExecutionPorts
{
    std::function<void(BoundExecution, TaskStream&, TaskPayloadReceiverFactory, TaskDone)> execute;
    std::function<std::variant<TaskStreamContract, TaskReport>(
        execution_contract::ExecutionAssignment, TaskRelay::Session&, TaskStreamContract
    )>
        relay;
    std::function<bool(const std::string&, execution_contract::ExecutionCode)> cancel;
};

struct TaskPublicationOptions
{
    NodeSessionIdentity localNode;
    TaskStreamOptions streams;
    NodeExecutionClientOptions remote;
};

/** @brief 发布完整输入或转发子流，统一本地/远端选择、取消和准确实例通道退役。
 * 目录及本地端口覆盖本对象与所有通信尾部。构造不调用端口；协调器须在启动前绑定一次。
 * 入站RPC中转流由相应协议适配器拥有，不与本对象的出站正文流混为同一排空事实。
 */
class TaskPublication final
{
public:
    TaskPublication(NodeService& nodes, TaskPublicationOptions options, LocalTaskExecutionPorts local = {});
    /** @brief 仅在启动前接线一次；重复绑定抛出logic_error。协调器覆盖全部子流准备与完成尾部。 */
    void BindCoordinator(TaskCoordinator& tasks);
    void Execute(
        const NodeDispatchTarget& target, BoundExecution execution, TaskPayloadReceiverFactory receiveResult,
        TaskDone done
    );
    /** @brief 核对父权限、建立准确绑定并接管子流完成责任；尚未绑定协调器时抛出logic_error。 */
    std::variant<TaskRelay::Dispatch, TaskReport> PrepareChildStream(TaskStreamChildRequest child);
    bool Cancel(const NodeDispatchTarget& target, const std::string& taskId, execution_contract::ExecutionCode reason);
    /** @brief 退役准确旧实例缓存，在途持有者继续存活。 */
    void RetireNode(const NodeSessionIdentity& session);
    void Close();
    bool WaitDrainedUntil(std::chrono::steady_clock::time_point deadline);
    std::uint64_t LocalDispatchCount() const;

private:
    bool MatchesLocalTarget(const NodeDispatchTarget& target) const;
    TaskRelay::Dispatch MakeChildDispatch(
        const NodeDispatchTarget& target, execution_contract::ExecutionAssignment metadata, TaskStreamContract contract
    );
    NodeService& m_nodes;
    NodeSessionIdentity m_localNode;
    LocalTaskExecutionPorts m_local;
    TaskStream m_streams;
    ExecutionControlChannels m_controlChannels;
    NodeExecutionClient m_nodeClient;
    TaskCoordinator* m_tasks = nullptr;
    std::atomic<std::uint64_t> m_localDispatches{0};
};
}  // namespace dcp
#endif  // DCP_PLATFORM_TASK_TASK_PUBLICATION_H

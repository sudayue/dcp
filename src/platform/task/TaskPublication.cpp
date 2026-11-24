#include "TaskPublication.h"

#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <utility>

#include "TaskCoordinator.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "node/NodeService.h"

namespace dcp {
TaskPublication::TaskPublication(NodeService& nodes, TaskPublicationOptions options, LocalTaskExecutionPorts local)
    : m_nodes(nodes)
    , m_localNode(std::move(options.localNode))
    , m_local(std::move(local))
    , m_streams(std::move(options.streams))
    , m_nodeClient(
          options.remote,
          [directory = &nodes](const NodeSessionIdentity& session) { return directory->IsCurrent(session); },
          [this](const execution_contract::ExecutionState& state, const std::string& nodeInstanceId) {
              if (m_tasks) {
                  m_tasks->ReportExecutionState(state, nodeInstanceId);
              }
          }
      )
{
    const bool hasLocal = static_cast<bool>(m_local.execute);
    if (hasLocal != static_cast<bool>(m_local.relay) || hasLocal != static_cast<bool>(m_local.cancel) ||
        (hasLocal && (m_localNode.endpoint.empty() || !IsValidUuid(m_localNode.instanceId)))) {
        throw std::invalid_argument("本地任务发布端口必须完整绑定同代节点身份");
    }
}
void TaskPublication::BindCoordinator(TaskCoordinator& tasks)
{
    if (m_tasks) {
        throw std::logic_error("任务发布不能重复绑定协调器");
    }
    m_tasks = &tasks;
}
bool TaskPublication::MatchesLocalTarget(const NodeDispatchTarget& target) const
{
    return m_local.execute && target.endpoint == m_localNode.endpoint &&
           target.nodeInstanceId == m_localNode.instanceId;
}
void TaskPublication::Execute(
    const NodeDispatchTarget& target, BoundExecution execution, TaskPayloadReceiverFactory receiveResult, TaskDone done
)
{
    if (MatchesLocalTarget(target)) {
        m_local.execute(std::move(execution), m_streams, std::move(receiveResult), std::move(done));
    } else {
        m_nodeClient.ExecuteTaskAsync(
            target, std::move(execution), m_streams, std::move(receiveResult), std::move(done)
        );
    }
}
TaskRelay::Dispatch TaskPublication::MakeChildDispatch(
    const NodeDispatchTarget& target, execution_contract::ExecutionAssignment metadata, TaskStreamContract contract
)
{
    TaskRelay::Dispatch dispatch;
    dispatch.contract = contract;
    if (MatchesLocalTarget(target)) {
        dispatch.open = [this, metadata = std::move(metadata), contract = std::move(contract)](TaskRelay::Session& relay
                        ) mutable { return m_local.relay(std::move(metadata), relay, std::move(contract)); };
    } else {
        dispatch.open = [this, target, metadata = std::move(metadata),
                         contract = std::move(contract)](TaskRelay::Session& relay) mutable {
            return m_nodeClient.OpenStream(target, std::move(metadata), relay, std::move(contract));
        };
    }
    return dispatch;
}
std::variant<TaskRelay::Dispatch, TaskReport> TaskPublication::PrepareChildStream(TaskStreamChildRequest child)
{
    if (!m_tasks) {
        throw std::logic_error("任务发布尚未绑定协调器");
    }
    auto prepared = m_tasks->PrepareChildTask(std::move(child));
    if (auto* failure = std::get_if<TaskReport>(&prepared)) {
        return std::move(*failure);
    }
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    auto contract = task->Contract();
    auto dispatch = MakeChildDispatch(task->Target(), task->Metadata(), std::move(contract));
    dispatch.open = [task, open = std::move(dispatch.open)](TaskRelay::Session& relay
                    ) -> std::variant<TaskStreamContract, TaskReport> {
        if (!task->Begin()) {
            return TaskReport{
                execution_contract::ExecutionFailure{
                    execution_contract::ExecutionCode::kUnavailable,
                    {},
                    std::nullopt,
                    execution_contract::ExecutionFact::kNotStarted
                },
                "子任务转发权已领取或任务已完成"
            };
        }
        return open(relay);
    };
    dispatch.callbacks.complete = [task](TaskReport report) { task->Complete(std::move(report)); };
    dispatch.callbacks.returned = [task] { task->ObserveReturned(); };
    return dispatch;
}

bool TaskPublication::Cancel(
    const NodeDispatchTarget& target, const std::string& taskId, execution_contract::ExecutionCode reason
)
{
    try {
        if (MatchesLocalTarget(target)) {
            return m_local.cancel(taskId, reason);
        }
        auto client = m_controlChannels.Acquire(target.endpoint, target.nodeInstanceId, [this, &target] {
            return m_nodes.IsCurrent({target.endpoint, target.nodeInstanceId});
        });
        return client->Cancel(taskId, reason, target.nodeInstanceId);
    } catch (...) {
        WARNLOG("任务取消通信异常，保留原任务与未知执行事实");
        return false;
    }
}
void TaskPublication::RetireNode(const NodeSessionIdentity& session)
{
    m_nodeClient.RemoveChannel({session.endpoint, session.instanceId});
    m_controlChannels.Retire(session.endpoint, session.instanceId);
}
void TaskPublication::Close()
{
    m_streams.Close();
}
bool TaskPublication::WaitDrainedUntil(std::chrono::steady_clock::time_point deadline)
{
    const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::max(deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero())
    );
    return m_streams.WaitDrained(remaining);
}
}  // namespace dcp

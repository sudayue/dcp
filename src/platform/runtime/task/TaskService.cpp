/** @file TaskService.cpp
 * @brief Worker 异步计算与请求生命周期准入
 */
#include "TaskService.h"

#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include <nlohmann/json.hpp>

#include "Log/Log.h"
#include "core/task/TaskAdmission.h"

namespace dcp {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionDone;
using execution_contract::ExecutionOutcome;

struct TaskService::Impl : std::enable_shared_from_this<Impl>
{
    class Permit
    {
    public:
        explicit Permit(std::shared_ptr<Impl> service)
            : m_service(std::move(service))
        {
        }
        Permit(Permit&& other) noexcept
            : m_service(std::move(other.m_service))
        {
        }
        Permit& operator=(Permit&&) = delete;
        Permit(const Permit&) = delete;
        Permit& operator=(const Permit&) = delete;
        ~Permit()
        {
            if (m_service) {
                std::lock_guard<std::mutex> lock(m_service->mutex);
                m_service->admission.Release();
                m_service->condition.notify_all();
            }
        }

    private:
        std::shared_ptr<Impl> m_service;
    };

    struct Call
    {
        Call(Permit admitted, ExecutionDone completion)
            : permit(std::move(admitted))
            , done(std::move(completion))
        {
        }
        void Complete(ExecutionOutcome result)
        {
            ExecutionDone completion;
            {
                std::lock_guard<std::mutex> lock(mutex);
                completion = std::move(done);
            }
            if (!completion) {
                return;
            }
            if (scope) {
                std::lock_guard<std::mutex> lock(owner->mutex);
                const auto found = owner->scopes.find(scope->scopeId);
                if (found != owner->scopes.end() && found->second.scope == *scope) {
                    owner->scopes.erase(found);
                }
            }
            try {
                completion(std::move(result));
            } catch (...) {
                ERRLOG("TaskService 完成通知发生异常");
            }
        }
        // 先清理上游捕获，再归还插件预留，最后归还 Permit；局部发起者也持有 Call，覆盖内联完成后的发起尾部。
        Permit permit;
        std::shared_ptr<Impl> owner;
        std::optional<execution_contract::TaskScope> scope;
        std::optional<PluginReservation> reservation;
        ExecutionDone done;
        std::mutex mutex;
    };

    Impl(TaskServiceOptions options, PluginService& service)
        : plugins(service)
        , admission(options.maxTasks)
    {
    }

    std::optional<Permit> TryAcquire()
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!admission.TryAcquire()) {
            return std::nullopt;
        }
        return std::optional<Permit>(std::in_place, shared_from_this());
    }

    void ExecuteAsync(
        execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline, ExecutionDone done
    )
    {
        if (!done) {
            throw std::invalid_argument("计算完成函数不得为空");
        }
        auto permit = TryAcquire();
        if (!permit) {
            done(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "Worker 未就绪或并发容量已满"));
            return;
        }
        std::shared_ptr<Call> call;
        try {
            call = std::make_shared<Call>(std::move(*permit), std::move(done));
            call->owner = shared_from_this();
            if (worker::TimePoint::clock::now() >= deadline) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kTimeout, "请求期限已到，尚未向插件发送"));
                return;
            }
            const auto selection = execution_contract::MakePluginSelection(invocation);
            auto reservation = plugins.ReserveTarget(
                selection, invocation.request.input.data.size(), invocation.maxResultBytes,
                invocation.expectedPluginInstanceId
            );
            if (!reservation) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kNotFound, "没有符合精确发布、合同和容量的插件")
                );
                return;
            }
            const auto& reserved = call->reservation.emplace(std::move(*reservation));
            const auto* operation = FindPluginOperation(reserved.Target().descriptor, invocation.request.operation);
            if (!operation || invocation.callerScope) {
                call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行操作或调用封装非法"));
                return;
            }
            if (!invocation.request.scope && (operation->kind == PluginOperationKind::kWorkflow ||
                                              operation->visibility == PluginOperationVisibility::kInternal)) {
                call->Complete(
                    ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "Workflow 或内部操作必须由控制节点授权")
                );
                return;
            }
            if (invocation.request.scope) {
                const auto& scope = *invocation.request.scope;
                if (scope.nodeInstanceId != nodeInstanceId || scope.pluginInstanceId != reserved.Target().instanceId ||
                    !controlInstanceId || scope.controlInstanceId != controlInstanceId() ||
                    scope.kind != operation->kind) {
                    call->Complete(ExecutionOutcome::Failed(
                        ExecutionCode::kInstanceMismatch, "执行 scope 与当前节点、插件或操作不符"
                    ));
                    return;
                }
                if (!authorize) {
                    call->Complete(ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "节点未装配控制执行授权"));
                    return;
                }
                if (auto failure = authorize(invocation)) {
                    call->Complete(std::move(*failure));
                    return;
                }
                deadline = std::min(
                    deadline, worker::TimePoint::clock::now() + std::chrono::milliseconds(invocation.remainingTimeoutMs)
                );
                // 控制确认是阻塞边界，随后再次核对当前代次和真实插件 token。
                if (scope.controlInstanceId != controlInstanceId() ||
                    !plugins.IsCurrent({reserved.Target().rpcEndpoint, reserved.Target().instanceId})) {
                    call->Complete(
                        ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "确认期间控制或插件代次已更换")
                    );
                    return;
                }
                bool registered;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    registered = admission.State() == TaskServiceState::kRunning &&
                                 scopes
                                     .emplace(
                                         scope.scopeId,
                                         LocalScope{
                                             scope,
                                             {reserved.Target().rpcEndpoint, reserved.Target().instanceId},
                                             deadline,
                                             execution_contract::MakePluginSelection(invocation),
                                             invocation.request.requestId,
                                             invocation.request.input.data.size(),
                                             invocation.maxResultBytes
                                         }
                                     )
                                     .second;
                    if (registered) {
                        call->scope = scope;
                    }
                }
                if (!registered) {
                    call->Complete(ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "执行 scope 重复或节点已关闭")
                    );
                    return;
                }
            }
            plugins.ExecuteAsync(reserved.Target(), std::move(invocation), deadline, [call](ExecutionOutcome outcome) {
                call->Complete(std::move(outcome));
            });
        } catch (const std::exception& error) {
            auto outcome =
                ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
            if (call) {
                call->Complete(std::move(outcome));
            } else {
                done(std::move(outcome));
            }
        }
    }

    void Close()
    {
        std::lock_guard<std::mutex> lock(mutex);
        admission.BeginStop();
    }

    void Stop()
    {
        std::unique_lock<std::mutex> lock(mutex);
        admission.BeginStop();
        condition.wait(lock, [this] { return admission.IsDrained(); });
        admission.FinishStop();
    }

    PluginService& plugins;
    struct LocalScope
    {
        execution_contract::TaskScope scope;
        worker::RuntimeToken token;
        worker::TimePoint deadline;
        PluginSelection selection;
        std::string requestId;
        std::size_t inputBytes;
        std::size_t maxResultBytes;
        bool executionClaimed = false;
    };
    std::string nodeInstanceId;
    std::function<std::string()> controlInstanceId;
    execution_contract::TaskExecutionAuthorizer authorize;
    std::unordered_map<std::string, LocalScope> scopes;
    mutable std::mutex mutex;
    std::condition_variable condition;
    TaskAdmission admission;
};

TaskService::TaskService(TaskServiceOptions options, PluginService& plugins)
    : m_impl(std::make_shared<Impl>(std::move(options), plugins))
{
}
TaskService::~TaskService()
{
    Stop();
}

void TaskService::ConfigureScopes(
    std::string nodeInstanceId, std::function<std::string()> controlInstanceId,
    execution_contract::TaskExecutionAuthorizer authorize
)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->admission.State() != TaskServiceState::kCreated) {
        throw std::logic_error("节点 scope 装配必须先于启动");
    }
    m_impl->nodeInstanceId = std::move(nodeInstanceId);
    m_impl->controlInstanceId = std::move(controlInstanceId);
    m_impl->authorize = std::move(authorize);
}

std::optional<ExecutionOutcome> TaskService::ValidateCaller(const execution_contract::TaskScope& caller) const
{
    Impl::LocalScope binding;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->scopes.find(caller.scopeId);
        if (m_impl->admission.State() != TaskServiceState::kRunning || found == m_impl->scopes.end() ||
            !(found->second.scope == caller) || caller.kind != PluginOperationKind::kWorkflow) {
            return ExecutionOutcome::Failed(
                ExecutionCode::kInvalidArgument, "本机父 scope 未登记、已关闭或不是 Workflow"
            );
        }
        binding = found->second;
    }
    if (worker::TimePoint::clock::now() >= binding.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "本机父执行期限已到");
    }
    if (!m_impl->controlInstanceId || caller.controlInstanceId != m_impl->controlInstanceId() ||
        !m_impl->plugins.IsCurrent(binding.token)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "父插件或控制进程代次已失效");
    }
    return std::nullopt;
}

std::optional<ExecutionOutcome> TaskService::AuthorizeExecution(
    execution_contract::ExecutionInvocation& metadata, std::size_t inputBytes
)
{
    if (!metadata.request.scope || metadata.callerScope) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行缺少唯一控制 scope");
    }
    const auto& scope = *metadata.request.scope;
    Impl::LocalScope binding;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        const auto found = m_impl->scopes.find(scope.scopeId);
        if (m_impl->admission.State() != TaskServiceState::kRunning || found == m_impl->scopes.end() ||
            !(found->second.scope == scope)) {
            return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行 scope 没有本机控制登记");
        }
        binding = found->second;
    }
    const auto selected = execution_contract::MakePluginSelection(metadata);
    if (selected.pluginId != binding.selection.pluginId || selected.version != binding.selection.version ||
        selected.packageDigest != binding.selection.packageDigest ||
        selected.operation != binding.selection.operation || !(selected.input == binding.selection.input) ||
        metadata.request.requestId != binding.requestId || inputBytes != binding.inputBytes ||
        metadata.maxResultBytes > binding.maxResultBytes ||
        metadata.expectedPluginInstanceId != scope.pluginInstanceId) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "插件执行合同、关联或预算与本机登记不符");
    }
    if (worker::TimePoint::clock::now() >= binding.deadline) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "本机执行期限已到");
    }
    if (!m_impl->controlInstanceId || scope.controlInstanceId != m_impl->controlInstanceId() ||
        !m_impl->plugins.IsCurrent(binding.token)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInstanceMismatch, "执行所属控制或插件实例代次已失效");
    }
    // 当前实例检查在锁外进行；领取时再核对登记未关闭，保证竞争请求只能领取一次。
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto current = m_impl->scopes.find(scope.scopeId);
    if (m_impl->admission.State() != TaskServiceState::kRunning || current == m_impl->scopes.end() ||
        !(current->second.scope == scope) || current->second.executionClaimed) {
        return ExecutionOutcome::Failed(ExecutionCode::kInvalidArgument, "执行 scope 已关闭或执行权已领取");
    }
    const auto remaining =
        std::chrono::duration_cast<std::chrono::milliseconds>(binding.deadline - worker::TimePoint::clock::now());
    if (remaining.count() <= 0) {
        return ExecutionOutcome::Failed(ExecutionCode::kTimeout, "领取执行权前绑定期限已到");
    }
    metadata.remainingTimeoutMs = std::min(metadata.remainingTimeoutMs, static_cast<std::uint64_t>(remaining.count()));
    current->second.executionClaimed = true;
    return std::nullopt;
}

bool TaskService::Start()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.Start();
}

void TaskService::Close()
{
    m_impl->Close();
}
void TaskService::Stop()
{
    m_impl->Stop();
}

void TaskService::ExecuteAsync(
    execution_contract::ExecutionInvocation invocation, worker::TimePoint deadline, ExecutionDone done
)
{
    const auto impl = m_impl;
    impl->ExecuteAsync(std::move(invocation), deadline, std::move(done));
}

TaskServiceState TaskService::GetState() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.State();
}
std::size_t TaskService::ActiveTaskCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->admission.ActiveCount();
}
std::size_t TaskService::MaxTaskCount() const
{
    return m_impl->admission.Capacity();
}
}  // namespace dcp

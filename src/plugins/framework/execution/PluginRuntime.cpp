#include "PluginRuntime.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "ExecutorResultPolicy.h"
#include "contracts/PluginContract.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using Clock = std::chrono::steady_clock;
}  // namespace

/** @brief 不反向拥有运行机制；资源、退出报告、排空租约按成员逆序依次释放。 */
struct PluginRuntime::Request
{
    RuntimeDrain::Lease drainLease;
    std::shared_ptr<ExecutionExitLease> executionLease;
    std::shared_ptr<RuntimeAdmissionLease> inputLease;
    std::shared_ptr<ExecutionTracker> executions;
    std::string taskId;
    std::string nodeInstanceId;
    PayloadEncoding outputEncoding;
    PluginSelection selected;
    std::string instanceId;
    std::chrono::steady_clock::time_point deadline;
    TaskDone done;
    std::mutex mutex;
    enum class Phase
    {
        kPrepared,
        kExecuting,
        kCompleted
    };
    Phase phase = Phase::kPrepared;
    std::string requestId;
    PluginExecutionBudget budget;
    PluginOperationKind operationKind = PluginOperationKind::kCompute;

    ~Request()
    {
        if (phase == Phase::kPrepared && executionLease) {
            executionLease->Returned();
            executionLease->Complete(ExecutionCode::kNotDispatched);
        }
    }

    explicit Request(RuntimeDrain::Lease lease, TaskDone completion)
        : drainLease(std::move(lease))
        , done(std::move(completion))
    {
    }
    void Complete(ExecutorOutcome candidate)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (phase == Phase::kCompleted) {
                return;
            }
            phase = Phase::kCompleted;
        }
        auto outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "尚未建立正式执行结果");
        try {
            if (const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&candidate.value)) {
                outcome = {*failure, std::move(candidate.message)};
            } else {
                auto& result = std::get<ExecutorSuccess>(candidate.value).result;
                execution_contract::ExecutionReceipt receipt{
                    {selected.release.pluginId, selected.release.version}, selected.operation, instanceId
                };
                outcome = {
                    ExecutionSuccess{outputEncoding, std::move(result), std::move(receipt)},
                    std::move(candidate.message)
                };
            }
        } catch (const std::exception& error) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "输出处理异常：" + std::string(error.what()));
        } catch (...) {
            outcome = ExecutionOutcome::Failed(ExecutionCode::kInternal, "输出处理发生未知异常");
        }
        if (outcome.IsSucceeded() && Clock::now() >= deadline) {
            if (!taskId.empty()) {
                executions->Cancel(taskId, ExecutionCode::kTimeout);
            }
            outcome = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "结果发布期间调用期限已过");
        }
        if (executionLease) {
            const bool wasNotStarted = outcome.WasNotStarted();
            const auto finalCode = executionLease->Complete(outcome.Code());
            if (finalCode != outcome.Code()) {
                const auto current = executions->Find(taskId);
                const bool mayContinue = current && current->phase < execution_contract::ExecutionPhase::kReturned;
                outcome = ExecutionOutcome::Failed(finalCode, "执行完成前已请求结束", {}, std::nullopt, mayContinue);
                if (wasNotStarted) {
                    outcome.ConfirmNotStarted();
                }
            }
        }
        // 完成权在输出处理之前已领取，任何回调异常都不能再次交付。
        try {
            if (!done) {
                return;
            }
            if (auto* success = std::get_if<ExecutionSuccess>(&outcome.value)) {
                done(
                    {TaskSuccess{
                         success->resultEncoding, payload::Payload(std::move(success->resultData)),
                         std::move(success->receipt)
                     },
                     std::move(outcome.message)}
                );
            } else {
                done(
                    {std::get<execution_contract::ExecutionFailure>(std::move(outcome.value)),
                     std::move(outcome.message)}
                );
            }
        } catch (...) {
            ERRLOG("插件统一执行入口完成通知异常");
        }
    }
    void Reject(ExecutionCode code, std::string message)
    {
        auto outcome = ExecutorOutcome::Rejected(code, std::move(message));
        if (executionLease) {
            executionLease->Returned();
        }
        // 本入口新形成的拒绝尚未经过执行机制；只在这里约束诊断消息。
        Complete(BoundCandidateResult(std::move(outcome), 0));
    }
};

PluginRuntime::PluginRuntime(
    std::unique_ptr<PluginExecutor> compute, std::unique_ptr<PluginWorkflowExecutor> workflow,
    PluginRuntimeOptions options
)
    : m_options(std::move(options))
    , m_admission(std::make_shared<RuntimeAdmission>(
          m_options.configuration.advertisement.capabilities.maxLiveSessions,
          m_options.configuration.maxRetainedInputSize
      ))
    , m_activity(std::make_shared<RuntimeActivity>(m_options.configuration.limits.maxRunning))
    , m_executions(std::make_shared<ExecutionTracker>())
{
    if (!m_options.shutdown) {
        throw std::invalid_argument("插件停止信号缺失");
    }
    const auto& configuration = m_options.configuration;
    const bool enablesCompute = configuration.Enables(PluginOperationKind::kCompute);
    const bool enablesWorkflow = configuration.Enables(PluginOperationKind::kWorkflow);
    if ((!enablesCompute && !enablesWorkflow) || (enablesCompute && !compute) || (enablesWorkflow && !workflow)) {
        throw std::invalid_argument("已启用操作缺少对应执行器");
    }
    if (enablesWorkflow && (!m_options.invokeTask || !m_options.files)) {
        throw std::invalid_argument("已启用 Workflow 缺少子调用端口或文件资源");
    }
    m_executions->SetExitReporter(std::move(m_options.reportExit));
    if (enablesCompute) {
        ComputeRuntimeOptions execution;
        execution.instanceId = m_options.configuration.instanceId;
        execution.enabledOperations = m_options.configuration.advertisement.capabilities.enabledOperations;
        execution.maxRunning = m_options.configuration.limits.maxRunning;
        execution.maxQueued = m_options.configuration.limits.maxQueued;
        execution.maxQueuedSize = m_options.configuration.limits.maxQueuedSize;
        execution.maxPayloadSize = m_options.configuration.limits.maxInputSize;
        execution.maxResultSize = m_options.configuration.limits.maxResultSize;
        execution.allowedThreads = m_options.configuration.allowedThreads;
        execution.executionTimeout = m_options.configuration.executionTimeout;
        execution.shutdownTimeout = m_options.configuration.shutdownTimeout;
        execution.shutdown = m_options.shutdown;
        execution.activity = m_activity;
        execution.admission = m_admission;
        m_compute = std::make_unique<ComputeRuntime>(std::move(compute), std::move(execution));
    }
    if (enablesWorkflow) {
        WorkflowRuntimeOptions execution;
        execution.maxLiveSessions = m_options.configuration.advertisement.capabilities.maxLiveSessions;
        execution.enabledOperations = m_options.configuration.advertisement.capabilities.enabledOperations;
        execution.maxInputSize = m_options.configuration.limits.maxInputSize;
        execution.maxResultSize = m_options.configuration.limits.maxResultSize;
        execution.maxRetainedInputSize = m_options.configuration.maxRetainedInputSize;
        execution.maxCallInputSize = m_options.configuration.maxCallInputSize;
        execution.maxCallWindow = m_options.configuration.maxCallWindow;
        execution.shutdownTimeout = m_options.configuration.shutdownTimeout;
        execution.shutdown = m_options.shutdown;
        execution.admission = m_admission;
        execution.files = m_options.files;
        execution.invokeTask = std::move(m_options.invokeTask);
        m_workflow = std::make_unique<WorkflowRuntime>(std::move(workflow), m_activity, std::move(execution));
    }
}

PluginRuntime::~PluginRuntime() = default;

std::variant<std::shared_ptr<PluginRuntime::Task>, TaskOutcome> PluginRuntime::PrepareTask(
    execution_contract::ExecutionAssignment metadata, std::size_t inputSize,
    std::chrono::steady_clock::time_point deadline
)
{
    auto rejected = std::make_shared<std::optional<TaskOutcome>>();
    auto request = std::make_shared<Request>(m_drain.Acquire(), TaskDone{[rejected](TaskOutcome result) {
                                                 rejected->emplace(std::move(result));
                                             }});
    PrepareRequest(request, std::move(metadata), inputSize, deadline);
    auto& rejection = *rejected;
    if (rejection) {
        return std::move(*rejection);
    }
    request->done = TaskDone{};
    return std::shared_ptr<Task>(new Task(*this, std::move(request)));
}

PluginRuntime::Task::Task(PluginRuntime& owner, std::shared_ptr<Request> request)
    : m_owner(owner)
    , m_request(std::move(request))
{
}

std::chrono::steady_clock::time_point PluginRuntime::Task::Deadline() const noexcept
{
    return m_request->deadline;
}

void PluginRuntime::Task::Execute(payload::Payload input, TaskDone done)
{
    if (!done) {
        throw std::invalid_argument("任务完成函数不得为空");
    }
    std::unique_lock<std::mutex> lock(m_request->mutex);
    if (m_request->phase != Request::Phase::kPrepared) {
        lock.unlock();
        try {
            done(TaskOutcome::Failed(
                ExecutionCode::kNotDispatched, "任务输入已经提交", execution_contract::ExecutionFact::kNotStarted
            ));
        } catch (...) {
            ERRLOG("重复任务提交的拒绝通知异常");
        }
        return;
    }
    m_request->phase = Request::Phase::kExecuting;
    m_request->done = std::move(done);
    lock.unlock();
    m_owner.DispatchInput(m_request, std::move(input));
}

void PluginRuntime::PrepareRequest(
    const std::shared_ptr<Request>& request, execution_contract::ExecutionAssignment metadata, std::size_t inputSize,
    std::chrono::steady_clock::time_point deadline
)
{
    request->deadline = deadline;
    request->executions = m_executions;
    try {
        if (metadata.binding.pluginInstanceId != m_options.configuration.instanceId) {
            request->Reject(ExecutionCode::kInstanceMismatch, "Plugin 执行实例失配");
            return;
        }
        const auto& target = metadata.selection.release;
        if (target.pluginId != m_options.configuration.advertisement.definition.release.pluginId ||
            target.version != m_options.configuration.advertisement.definition.release.version) {
            request->Reject(ExecutionCode::kNotFound, "固定实现或发布与当前插件不一致");
            return;
        }
        request->selected = metadata.selection;
        const auto& selected = request->selected;
        request->instanceId = m_options.configuration.instanceId;
        const auto* operation =
            FindPluginOperation(m_options.configuration.advertisement.definition.operations, selected.operation);
        if (!operation) {
            request->Reject(ExecutionCode::kInvalidArgument, "操作与登记合同不一致");
            return;
        }
        const auto* capability = m_options.configuration.advertisement.capabilities.FindOperation(selected.operation);
        if (!capability || inputSize > capability->maxInputSize) {
            request->Reject(ExecutionCode::kUnavailable, "操作未启用或输入超过本实例固定容量");
            return;
        }
        request->outputEncoding = operation->outputEncoding;
        request->taskId = metadata.binding.taskId;
        request->nodeInstanceId = metadata.binding.nodeInstanceId;
        const auto& taskId = request->taskId;
        if (taskId.empty() || metadata.binding.rootTaskId.empty() || request->nodeInstanceId.empty() ||
            metadata.binding.controlInstanceId.empty()) {
            request->Reject(ExecutionCode::kInvalidArgument, "统一执行入口缺少完整控制任务绑定");
            return;
        }
        {
            if (!m_options.authorize) {
                request->Reject(ExecutionCode::kInvalidArgument, "插件宿主未装配本机执行确认");
                return;
            }
            request->executionLease = m_executions->Admit(taskId, request->nodeInstanceId);
            if (!request->executionLease) {
                request->Reject(ExecutionCode::kNotDispatched, "执行记录容量不足或任务重复");
                return;
            }
        }
        request->inputLease = m_admission->AcquireSession(inputSize);
        if (!request->inputLease) {
            request->Reject(ExecutionCode::kUnavailable, "插件输入真实副本容量不足或正在停止");
            return;
        }
        PluginExecutionBudget budget;
        budget.deadline = deadline;
        budget.binding = metadata.binding;
        budget.executionLease = request->executionLease;
        budget.preparedSessionLease = request->inputLease;
        budget.stopRequested = [lease = request->executionLease, shutdown = m_options.shutdown] {
            return (lease && lease->StopRequested()) || shutdown->Deadline() != Clock::time_point::max();
        };
        request->requestId = std::move(metadata.requestId);
        request->budget = std::move(budget);
        request->operationKind = operation->kind;
    } catch (const std::exception& error) {
        request->Reject(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
    } catch (...) {
        request->Reject(ExecutionCode::kInternal, "插件执行边界发生未知异常");
    }
}

void PluginRuntime::DispatchInput(const std::shared_ptr<Request>& request, payload::Payload input)
{
    try {
        auto deadline = request->deadline;
        auto budget = std::move(request->budget);
        // 输入已完整接管并核对实际长度，才向本机节点领取一次执行权。
        const execution_contract::ExecutionReference reference{
            request->taskId, request->instanceId, request->nodeInstanceId
        };
        if (auto failure = m_options.authorize(reference, deadline)) {
            request->Reject(failure->Code(), failure->message);
            return;
        }
        request->deadline = deadline;
        budget.deadline = deadline;
        TaskRequest task{request->requestId, request->selected.operation, std::move(input)};
        if (Clock::now() >= deadline || budget.stopRequested()) {
            const auto code = Clock::now() >= deadline ? ExecutionCode::kTimeout : ExecutionCode::kCancelled;
            request->Reject(code, "输入准备期间已请求结束");
            return;
        }
        auto completion = [request](ExecutorOutcome result) { request->Complete(std::move(result)); };
        if (request->operationKind == PluginOperationKind::kWorkflow) {
            m_workflow->CalculateTaskAsync(std::move(task), std::move(budget), std::move(completion));
        } else {
            m_compute->CalculateTaskAsync(std::move(task), std::move(budget), std::move(completion));
        }
    } catch (const std::exception& error) {
        request->Reject(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
    } catch (...) {
        request->Reject(ExecutionCode::kInternal, "插件执行边界发生未知异常");
    }
}

bool PluginRuntime::Cancel(const std::string& taskId, ExecutionCode reason)
{
    const bool accepted = m_executions->Cancel(taskId, reason);
    if (accepted && m_compute) {
        m_compute->Cancel(taskId, reason);
    }
    return accepted;
}
std::optional<execution_contract::ExecutionState> PluginRuntime::Find(const std::string& taskId) const
{
    return m_executions->Find(taskId);
}
const PluginInstanceConfiguration& PluginRuntime::Configuration() const noexcept
{
    return m_options.configuration;
}
const PluginAdvertisement& PluginRuntime::Advertisement() const noexcept
{
    return m_options.configuration.advertisement;
}
const std::string& PluginRuntime::InstanceId() const noexcept
{
    return m_options.configuration.instanceId;
}
const std::string& PluginRuntime::InstanceName() const noexcept
{
    return m_options.configuration.instanceName;
}
PluginRuntimeSnapshot PluginRuntime::Snapshot() const
{
    PluginRuntimeSnapshot result;
    if (m_compute) {
        result.compute = m_compute->Snapshot();
    }
    if (m_workflow) {
        result.workflow = m_workflow->Snapshot();
    }
    result.admission = m_admission->Snapshot();
    result.executions = m_executions->Snapshot();
    if (m_options.files) {
        result.payload = m_options.files->Snapshot();
    }
    result.activity = m_activity->Active();
    result.stopping = result.admission.stopping;
    return result;
}
void PluginRuntime::RequestStop()
{
    m_admission->Close();
    if (m_compute) {
        m_compute->RequestStop();
    }
    if (m_workflow) {
        m_workflow->RequestStop();
    }
}
bool PluginRuntime::WaitStopped()
{
    std::lock_guard<std::mutex> stopLock(m_stopMutex);
    bool clean = true;
    if (m_workflow) {
        clean = m_workflow->WaitStopped();
    }
    if (m_compute) {
        clean = m_compute->WaitStopped() && clean;
    }
    const auto deadline = m_options.shutdown->Deadline();
    clean = m_drain.WaitUntil(deadline) && clean;
    clean = m_executions->WaitReportsDrained(deadline) && clean;
    if (!clean) {
        return false;
    }
    if (!m_ownedResourcesDrained) {
        try {
            if (m_options.drainOwnedResources && !m_options.drainOwnedResources(deadline)) {
                return false;
            }
        } catch (...) {
            return false;
        }
        m_ownedResourcesDrained = true;
    }
    return true;
}
void PluginRuntime::Stop()
{
    RequestStop();
    (void)WaitStopped();
}
}  // namespace dcp::plugin

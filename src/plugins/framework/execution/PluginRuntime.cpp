#include "PluginRuntime.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "AbiPlugin.h"
#include "ExecutorResultPolicy.h"
#include "contracts/PluginContract.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
using Clock = std::chrono::steady_clock;
}  // namespace

/** @brief 不反向拥有运行机制；资源、退出报告、排空租约按成员逆序依次释放。 */
struct PluginRuntime::Request
{
    RuntimeDrain::Lease drainLease;
    std::shared_ptr<ExecutionExitLease> executionLease;
    std::shared_ptr<RuntimeAdmissionLease> inputLease;
    std::shared_ptr<ExecutionTracker> executions;
    execution_contract::ExecutionAssignment assignment;
    EnabledOperation operation;
    std::size_t inputSize = 0;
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

    ~Request()
    {
        if (phase == Phase::kPrepared && executionLease) {
            executionLease->Returned();
            executionLease->Complete(ExecutionCode::kNotDispatched);
        }
    }

    explicit Request(RuntimeDrain::Lease lease)
        : drainLease(std::move(lease))
    {
    }
    void Complete(RuntimeOutcome candidate)
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (phase == Phase::kCompleted) {
                return;
            }
            phase = Phase::kCompleted;
        }
        // 完成权在输出处理之前已领取，任何回调异常都不能再次交付。
        try {
            auto outcome = BuildOutcome(std::move(candidate));
            if (done) {
                done(std::move(outcome));
            }
        } catch (...) {
            ERRLOG("插件统一执行入口完成通知异常");
        }
    }
    /** @brief 准备记录尚未公开，不存在执行提交；直接返回拒绝并完成已有账本记录。 */
    TaskOutcome FailPreparation(ExecutorOutcome candidate)
    {
        if (executionLease) {
            executionLease->Returned();
        }
        phase = Phase::kCompleted;
        return BuildOutcome(BoundCandidateResult(std::move(candidate), 0));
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

private:
    /** @brief 完成权领取后转换候选并提交唯一终态；同步准备与异步执行共用取消竞争规则。 */
    TaskOutcome BuildOutcome(RuntimeOutcome candidate)
    {
        auto outcome =
            TaskOutcome::Failed(ExecutionCode::kInternal, "尚未建立正式执行结果", ExecutionFact::kUnspecified);
        try {
            if (auto* failure = std::get_if<execution_contract::ExecutionFailure>(&candidate.outcome.value)) {
                outcome = {std::move(*failure), std::move(candidate.outcome.message)};
            } else {
                auto& success = std::get<ExecutorSuccess>(candidate.outcome.value);
                auto body = candidate.nativeBody ? std::move(*candidate.nativeBody)
                                                 : payload::Payload(std::move(success.result));
                execution_contract::ExecutionReceipt receipt{
                    assignment.selection.release, assignment.selection.operation, assignment.binding.pluginInstanceId
                };
                outcome = {
                    TaskSuccess{assignment.selectedOutputEncoding, std::move(body), std::move(receipt)},
                    std::move(candidate.outcome.message)
                };
            }
        } catch (const std::exception& error) {
            outcome = TaskOutcome::Failed(
                ExecutionCode::kInternal, "输出处理异常：" + std::string(error.what()), ExecutionFact::kUnspecified
            );
        } catch (...) {
            outcome =
                TaskOutcome::Failed(ExecutionCode::kInternal, "输出处理发生未知异常", ExecutionFact::kUnspecified);
        }
        if (outcome.IsSucceeded() && Clock::now() >= deadline) {
            if (!assignment.binding.taskId.empty()) {
                executions->Cancel(assignment.binding.taskId, ExecutionCode::kTimeout);
            }
            outcome =
                TaskOutcome::Failed(ExecutionCode::kTimeout, "结果发布期间调用期限已过", ExecutionFact::kUnspecified);
        }
        if (executionLease) {
            const bool wasNotStarted = outcome.WasNotStarted();
            const auto finalCode = executionLease->Complete(outcome.Code());
            if (finalCode != outcome.Code()) {
                const auto current = executions->Find(assignment.binding.taskId);
                const bool mayContinue = current && current->phase < execution_contract::ExecutionPhase::kReturned;
                const auto fact = mayContinue ? ExecutionFact::kMayContinue : ExecutionFact::kUnspecified;
                outcome = TaskOutcome::Failed(finalCode, "执行完成前已请求结束", fact);
                if (wasNotStarted) {
                    outcome.ConfirmNotStarted();
                }
            }
        }
        return outcome;
    }
};

PluginRuntime::PluginRuntime(PluginInstance plugin, PluginRuntimeOptions options)
    : m_plugin(std::move(plugin))
    , m_configuration(std::make_shared<const PluginInstanceConfiguration>(std::move(options.configuration)))
    , m_authorize(std::move(options.authorize))
    , m_shutdown(std::move(options.shutdown))
    , m_files(std::move(options.files))
    , m_admission(std::make_shared<RuntimeAdmission>(
          m_configuration->execution.maxLiveSessions, m_configuration->execution.maxRetainedInputBytes
      ))
    , m_executions(std::make_shared<ExecutionTracker>())
{
    if (!std::visit([](const auto& instance) { return bool(instance); }, m_plugin) || !m_shutdown) {
        throw std::invalid_argument("插件实体或停止信号缺失");
    }
    const auto& execution = m_configuration->execution;
    // 本入口也供独立消费者装配；不能假定调用者经过宿主的资源初始化边界。
    if (const auto error = execution.Validate(Publication())) {
        throw std::invalid_argument(*error);
    }
    if (execution.author.operations.empty()) {
        throw std::invalid_argument("插件至少启用一个操作");
    }
    m_executions->SetExitReporter(std::move(options.reportExit));
    {
        ExecutionRuntimeOptions mechanism;
        mechanism.configuration = m_configuration;
        mechanism.shutdown = m_shutdown;
        mechanism.admission = m_admission;
        mechanism.children.files = m_files;
        mechanism.children.invokeTask = std::move(options.invokeTask);
        m_execution = std::make_unique<ExecutionRuntime>(m_plugin, std::move(mechanism));
    }
}

PluginRuntime::~PluginRuntime() = default;

std::variant<std::shared_ptr<PluginRuntime::Task>, TaskOutcome> PluginRuntime::PrepareTask(
    execution_contract::ExecutionAssignment metadata, std::size_t inputSize,
    std::chrono::steady_clock::time_point deadline
)
{
    auto request = std::make_shared<Request>(m_drain.Acquire());
    if (auto rejection = PrepareRequest(request, std::move(metadata), inputSize, deadline)) {
        return request->FailPreparation(std::move(*rejection));
    }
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

TaskStreamContract PluginRuntime::Task::Contract() const
{
    const auto& request = *m_request;
    return {
        {request.assignment.requestId, request.inputSize, request.operation.maxInputBytes,
         request.operation.maxResultBytes, request.deadline},
        request.assignment.selection,
        request.operation.operation.inputEncoding,
        request.assignment.selectedOutputEncoding,
        request.assignment.binding.pluginInstanceId
    };
}

TaskPayloadReceiverFactory PluginRuntime::Task::InputReceiver() const
{
    const auto* abi = std::get_if<std::shared_ptr<AbiPlugin>>(&m_owner.m_plugin);
    if (!abi || !(*abi)->HasNativeInput()) {
        return {};
    }
    return
        [plugin =
             *abi](PayloadEncoding, std::size_t size) -> std::variant<payload::PayloadReceiver, storage::FileFailure> {
            try {
                return plugin->BeginNativeInput(size);
            } catch (const std::bad_alloc&) {
                return storage::FileFailure{storage::FileCode::kCapacity, "插件输入接收容量不足"};
            }
        };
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

std::optional<ExecutorOutcome> PluginRuntime::PrepareRequest(
    const std::shared_ptr<Request>& request, execution_contract::ExecutionAssignment metadata, std::size_t inputSize,
    std::chrono::steady_clock::time_point deadline
)
{
    request->deadline = deadline;
    request->executions = m_executions;
    try {
        request->assignment = std::move(metadata);
        const auto& assignment = request->assignment;
        if (assignment.binding.pluginInstanceId != m_configuration->instanceId) {
            return ExecutorOutcome::Rejected(ExecutionCode::kInstanceMismatch, "Plugin 执行实例失配");
        }
        const auto& target = assignment.selection.release;
        if (target != Publication().Contract().release) {
            return ExecutorOutcome::Rejected(ExecutionCode::kNotFound, "固定实现或发布与当前插件不一致");
        }
        const auto& selected = assignment.selection;
        const auto* enabled = m_configuration->execution.author.FindOperation(selected.operation);
        if (!enabled) {
            if (!MatchesPluginSelection(Publication().Contract(), selected)) {
                return ExecutorOutcome::Rejected(ExecutionCode::kInvalidArgument, "操作与登记合同不一致");
            }
            return ExecutorOutcome::Rejected(ExecutionCode::kUnavailable, "操作未启用");
        }
        if (inputSize > enabled->maxInputBytes) {
            return ExecutorOutcome::Rejected(ExecutionCode::kUnavailable, "输入超过本实例固定容量");
        }
        const auto selectedOutput = ResolveOutputEncoding(enabled->operation, assignment.selectedOutputEncoding);
        if (ValidatePayloadEncoding(assignment.selectedOutputEncoding) || !selectedOutput) {
            return ExecutorOutcome::Rejected(ExecutionCode::kInvalidArgument, "本次输出编码不属于登记操作能力");
        }
        request->assignment.selectedOutputEncoding = *selectedOutput;
        request->operation = *enabled;
        request->inputSize = inputSize;
        const auto& taskId = assignment.binding.taskId;
        if (taskId.empty() || assignment.binding.rootTaskId.empty() || assignment.binding.nodeInstanceId.empty() ||
            assignment.binding.controlInstanceId.empty()) {
            return ExecutorOutcome::Rejected(ExecutionCode::kInvalidArgument, "统一执行入口缺少完整控制任务绑定");
        }
        {
            if (!m_authorize) {
                return ExecutorOutcome::Rejected(ExecutionCode::kInvalidArgument, "插件宿主未装配本机执行确认");
            }
            request->executionLease = m_executions->Admit(taskId, assignment.binding.nodeInstanceId);
            if (!request->executionLease) {
                return ExecutorOutcome::Rejected(ExecutionCode::kNotDispatched, "执行记录容量不足或任务重复");
            }
        }
        request->inputLease = m_admission->AcquireSession(inputSize);
        if (!request->inputLease) {
            return ExecutorOutcome::Rejected(ExecutionCode::kUnavailable, "插件输入真实副本容量不足或正在停止");
        }
    } catch (const std::exception& error) {
        return ExecutorOutcome::Rejected(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
    } catch (...) {
        return ExecutorOutcome::Rejected(ExecutionCode::kInternal, "插件执行边界发生未知异常");
    }
    return std::nullopt;
}

void PluginRuntime::DispatchInput(const std::shared_ptr<Request>& request, payload::Payload input)
{
    try {
        auto deadline = request->deadline;
        PluginExecutionBudget budget;
        budget.deadline = deadline;
        budget.binding = request->assignment.binding;
        budget.executionLease = request->executionLease;
        budget.preparedSessionLease = request->inputLease;
        budget.stopRequested = [lease = request->executionLease, shutdown = m_shutdown] {
            return (lease && lease->StopRequested()) || shutdown->Deadline() != Clock::time_point::max();
        };
        // 输入已完整接管并核对实际长度，才向本机节点领取一次执行权。
        const execution_contract::ExecutionReference reference{
            request->assignment.binding.taskId, request->assignment.binding.pluginInstanceId,
            request->assignment.binding.nodeInstanceId
        };
        if (auto failure = m_authorize(reference, deadline)) {
            request->Reject(failure->Code(), failure->message);
            return;
        }
        request->deadline = deadline;
        budget.deadline = deadline;
        PluginExecutionTask task{
            request->assignment.requestId, request->operation, std::move(input),
            request->assignment.selectedOutputEncoding
        };
        if (Clock::now() >= deadline || budget.stopRequested()) {
            const auto code = Clock::now() >= deadline ? ExecutionCode::kTimeout : ExecutionCode::kCancelled;
            request->Reject(code, "输入准备期间已请求结束");
            return;
        }
        auto completion = [request](RuntimeOutcome result) { request->Complete(std::move(result)); };
        m_execution->CalculateAsync(std::move(task), std::move(budget), std::move(completion));
    } catch (const std::exception& error) {
        request->Reject(ExecutionCode::kInternal, "无法发起插件执行：" + std::string(error.what()));
    } catch (...) {
        request->Reject(ExecutionCode::kInternal, "插件执行边界发生未知异常");
    }
}

bool PluginRuntime::Cancel(const std::string& taskId, ExecutionCode reason)
{
    const bool accepted = m_executions->Cancel(taskId, reason);
    if (accepted && m_execution) {
        m_execution->Cancel(taskId, reason);
    }
    return accepted;
}
std::optional<execution_contract::ExecutionState> PluginRuntime::Find(const std::string& taskId) const
{
    return m_executions->Find(taskId);
}
const PluginInstanceConfiguration& PluginRuntime::Configuration() const noexcept
{
    return *m_configuration;
}
const PluginPublication& PluginRuntime::Publication() const
{
    return std::visit([](const auto& instance) -> const PluginPublication& { return *instance; }, m_plugin);
}
PluginAdvertisement PluginRuntime::Advertisement() const
{
    return m_configuration->execution.Advertise(Publication());
}
const std::string& PluginRuntime::InstanceId() const noexcept
{
    return m_configuration->instanceId;
}
const std::string& PluginRuntime::InstanceName() const noexcept
{
    return m_configuration->instanceName;
}
PluginRuntimeSnapshot PluginRuntime::Snapshot() const
{
    PluginRuntimeSnapshot result;
    if (m_execution) {
        result.execution = m_execution->Snapshot();
    }
    result.admission = m_admission->Snapshot();
    result.executions = m_executions->Snapshot();
    if (m_files) {
        result.payload = m_files->Snapshot();
    }
    result.activity = result.execution.active;
    result.stopping = result.admission.stopping;
    return result;
}
void PluginRuntime::RequestStop()
{
    m_admission->Close();
    if (m_execution) {
        m_execution->RequestStop();
    }
}
bool PluginRuntime::WaitStopped()
{
    std::lock_guard<std::mutex> stopLock(m_stopMutex);
    bool clean = true;
    if (m_execution) {
        clean = m_execution->WaitStopped() && clean;
    }
    const auto deadline = m_shutdown->Deadline();
    clean = m_drain.WaitUntil(deadline) && clean;
    clean = m_executions->WaitReportsDrained(deadline) && clean;
    return clean;
}
void PluginRuntime::Stop()
{
    RequestStop();
    (void)WaitStopped();
}
}  // namespace dcp::plugin

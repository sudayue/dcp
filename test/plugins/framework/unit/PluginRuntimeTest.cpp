#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "support/ExecutionFixture.h"
#include "support/PluginCapabilitiesTestSupport.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class Compute final : public PluginExecutor
{
public:
    explicit Compute(std::function<ExecutorOutcome(const ExecutionRequest&)> run)
        : m_run(std::move(run))
    {
    }
    dcp::plugin::ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext&) override
    {
        return m_run(request);
    }

private:
    std::function<ExecutorOutcome(const ExecutionRequest&)> m_run;
};
class Workflow final : public PluginWorkflowExecutor
{
public:
    explicit Workflow(std::function<ExecutorOutcome(const ExecutionRequest&)> run)
        : m_run(std::move(run))
    {
    }
    dcp::plugin::ExecutorOutcome ExecuteWorkflow(const ExecutionRequest& request, const WorkflowContext&) override
    {
        return m_run(request);
    }

private:
    std::function<ExecutorOutcome(const ExecutionRequest&)> m_run;
};

class PluginRuntimeTest : public ::testing::TestWithParam<bool>
{
protected:
    void SetUp() override
    {
        const auto publication = test::TestDescriptor();
        m_options.descriptor = {
            publication.release, publication.displayName, publication.operations, publication.limits
        };
        m_options.descriptor.operations.front().kind =
            GetParam() ? PluginOperationKind::kWorkflow : PluginOperationKind::kCompute;
        m_options.instanceId = GenerateUuidV4();
        m_options.instanceName = "统一入口测试";
        m_options.policy = {dcp::test::EnabledCapabilities(m_options.descriptor).enabledOperations, 64};
        m_options.executions = std::make_shared<ExecutionTracker>();
        m_options.admission = std::make_shared<RuntimeAdmission>(64, 2 * 1024 * 1024);
        m_options.activity = std::make_shared<RuntimeActivity>(1);
        m_options.shutdown = std::make_shared<PluginShutdown>();
        m_options.authorize = [](auto&) { return std::optional<ExecutionOutcome>{}; };
        m_directory = std::filesystem::temp_directory_path() / ("dcp-unified-runtime-" + GenerateUuidV4());
        payload::FileStoreOptions storage;
        storage.directory = m_directory;
        storage.maxTotalBytes = 2 * 1024 * 1024;
        storage.maxResultBytes = 1024 * 1024;
        storage.minFreeBytes = 0;
        m_options.files = std::make_shared<payload::FileStore>(storage);
    }
    void TearDown() override
    {
        if (m_runtime) {
            m_runtime->RequestStop();
            EXPECT_TRUE(m_runtime->WaitStopped());
            m_runtime.reset();
        }
        m_options.files.reset();
        std::filesystem::remove_all(m_directory);
    }
    void Build(std::function<ExecutorOutcome()> run, const PluginRuntimeOptions* supplied = nullptr)
    {
        BuildInput([run = std::move(run)](const ExecutionRequest&) { return run(); }, supplied);
    }
    void BuildInput(
        std::function<ExecutorOutcome(const ExecutionRequest&)> run, const PluginRuntimeOptions* supplied = nullptr
    )
    {
        ComputeRuntimeOptions compute;
        compute.instanceId = m_options.instanceId;
        compute.activity = m_options.activity;
        compute.admission = m_options.admission;
        compute.shutdown = m_options.shutdown;
        compute.executionTimeout = 0ms;
        compute.shutdownTimeout = 40ms;
        WorkflowRuntimeOptions workflow;
        workflow.admission = m_options.admission;
        workflow.shutdown = m_options.shutdown;
        workflow.shutdownTimeout = 40ms;
        std::unique_ptr<ComputeRuntime> computeRuntime;
        std::unique_ptr<WorkflowRuntime> workflowRuntime;
        if (GetParam()) {
            workflowRuntime = std::make_unique<WorkflowRuntime>(
                std::make_unique<Workflow>(std::move(run)),
                [](auto, auto done) {
                    done(ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "测试未装配子调用"));
                    return WorkflowCancellation{};
                },
                m_options.activity, workflow
            );
        } else {
            computeRuntime = std::make_unique<ComputeRuntime>(std::make_unique<Compute>(std::move(run)), compute);
        }
        m_runtime = std::make_unique<PluginRuntime>(
            std::move(computeRuntime), std::move(workflowRuntime), supplied ? *supplied : m_options
        );
    }
    execution_contract::BoundExecution Invocation()
    {
        auto value = test::TestInvocation("{}");
        value.maxResultBytes = 1024 * 1024;
        value.remainingTimeoutMs = 1000;
        m_taskId = GenerateUuidV4();
        value.binding.taskId = m_taskId;
        value.binding.rootTaskId = m_taskId;
        value.binding.pluginInstanceId = m_options.instanceId;
        value.binding.nodeInstanceId = "11111111-1111-4111-8111-111111111111";
        value.binding.controlInstanceId = "22222222-2222-4222-8222-222222222222";
        return value;
    }
    ExecutionOutcome Execute(execution_contract::BoundExecution invocation)
    {
        std::promise<ExecutionOutcome> result;
        auto future = result.get_future();
        m_runtime->Execute(
            m_options.instanceId, std::move(invocation), std::chrono::steady_clock::now() + 1s,
            [&result](ExecutionOutcome outcome) { result.set_value(std::move(outcome)); }
        );
        return future.get();
    }
    execution_contract::ExecutionAuthorization Metadata(execution_contract::BoundExecution invocation)
    {
        return {
            execution_contract::MakePluginSelection(invocation),
            std::move(invocation.binding),
            std::move(invocation.request.requestId),
            invocation.remainingTimeoutMs,
            invocation.maxResultBytes,
            invocation.request.input.ByteSize(),
            {}
        };
    }
    TaskOutcome ExecuteTask(execution_contract::ExecutionAuthorization metadata, payload::Payload input)
    {
        std::promise<TaskOutcome> result;
        auto future = result.get_future();
        m_runtime->ExecuteTask(
            std::move(metadata), std::move(input), std::chrono::steady_clock::now() + 1s,
            [&result](TaskOutcome outcome) { result.set_value(std::move(outcome)); }
        );
        return future.get();
    }
    payload::Payload FileInput(PayloadSchema schema, const std::string& bytes)
    {
        payload::FileStoreOptions options;
        options.directory = m_directory / "input";
        options.minFreeBytes = 0;
        payload::FileStore files(options);
        auto received = payload::PayloadReceiver::Begin(schema, bytes.size(), bytes.size(), files);
        auto& receiver = std::get<payload::PayloadReceiver>(received);
        EXPECT_FALSE(receiver.Write(bytes));
        auto result = receiver.Finish();
        return std::get<payload::Payload>(std::move(result));
    }
    PluginRuntimeOptions m_options;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::filesystem::path m_directory;
    std::string m_taskId;
};

TEST_P(PluginRuntimeTest, NativeLargeResultBelongsToCallerWithoutPublication)
{
    const std::string bytes(payload::kInlineBytes + 1, 'r');
    Build([bytes] { return ExecutorOutcome::Succeeded(bytes); });
    auto metadata = Metadata(Invocation());
    auto result = ExecuteTask(metadata, payload::Payload(metadata.selection.input, "{}"));
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    auto& success = std::get<TaskSuccess>(result.value);
    EXPECT_EQ(success.receipt.pluginInstanceId, m_options.instanceId);
    EXPECT_EQ(m_options.files->Snapshot().entries, 0U);
    m_runtime->RequestStop();
    ASSERT_TRUE(m_runtime->WaitStopped());
    m_runtime.reset();
    auto body = std::move(success.result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(body));
    EXPECT_EQ(std::get<std::string>(body), bytes);
}

TEST_P(PluginRuntimeTest, NativeFileInputIsOwnedByTheUnifiedMechanism)
{
    const std::string bytes(payload::kInlineBytes + 1, 'i');
    BuildInput([&bytes](const ExecutionRequest& request) {
        EXPECT_EQ(request.input.Bytes(), bytes);
        return ExecutorOutcome::Succeeded("ok");
    });
    auto metadata = Metadata(Invocation());
    metadata.inputBytes = bytes.size();
    auto input = FileInput(metadata.selection.input, bytes);
    ASSERT_FALSE(input.IsMemory());
    auto result = ExecuteTask(metadata, std::move(input));
    EXPECT_TRUE(result.IsSucceeded()) << result.message;
}

TEST_P(PluginRuntimeTest, NativeInputMetadataMismatchNeverExecutes)
{
    std::atomic<int> executions{0};
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto metadata = Metadata(Invocation());
    metadata.inputBytes = 3;
    const auto result = ExecuteTask(metadata, payload::Payload(metadata.selection.input, "{}"));
    EXPECT_EQ(result.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(
        std::get<execution_contract::ExecutionFailure>(result.value).fact,
        execution_contract::ExecutionFact::kNotStarted
    );
    EXPECT_EQ(executions.load(), 0);
}

TEST_P(PluginRuntimeTest, NativeFileMaterializationMustReserveTheAdditionalMemory)
{
    std::atomic<int> executions{0};
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    const std::string bytes(payload::kInlineBytes + 1, 'i');
    auto metadata = Metadata(Invocation());
    metadata.inputBytes = bytes.size();
    auto input = FileInput(metadata.selection.input, bytes);
    auto occupied = m_options.admission->AcquireInputs(2 * 1024 * 1024 - bytes.size());
    ASSERT_TRUE(occupied);
    const auto result = ExecuteTask(metadata, std::move(input));
    EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(executions.load(), 0);
    occupied.reset();
}

TEST_P(PluginRuntimeTest, PreparedTaskReservesInputAndSessionBeforeReceivingAndReturnsThemOnAbandon)
{
    Build([] { return ExecutorOutcome::Succeeded("{}"); });
    auto metadata = Metadata(Invocation());
    auto prepared = m_runtime->PrepareTask(metadata, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    auto task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
    EXPECT_EQ(m_options.admission->Snapshot().sessions, 1U);
    EXPECT_EQ(m_options.admission->Snapshot().inputBytes, metadata.inputBytes);
    task.reset();
    EXPECT_EQ(m_options.admission->Snapshot().sessions, 0U);
    EXPECT_EQ(m_options.admission->Snapshot().inputBytes, 0U);
    const auto state = m_runtime->Find(metadata.binding.taskId);
    ASSERT_TRUE(state);
    EXPECT_EQ(state->phase, execution_contract::ExecutionPhase::kDrained);
    EXPECT_EQ(state->terminalCode, ExecutionCode::kNotDispatched);
}

TEST_P(PluginRuntimeTest, PreparedTaskTransfersOneReservationAndRejectsDuplicateInput)
{
    std::atomic<int> executions{0};
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto metadata = Metadata(Invocation());
    auto prepared = m_runtime->PrepareTask(metadata, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    auto task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
    std::promise<TaskOutcome> completed;
    auto ready = completed.get_future();
    task->Execute(payload::Payload(metadata.selection.input, "{}"), [&](TaskOutcome result) {
        completed.set_value(std::move(result));
    });
    EXPECT_TRUE(ready.get().IsSucceeded());
    std::promise<TaskOutcome> duplicate;
    auto rejected = duplicate.get_future();
    task->Execute(payload::Payload(metadata.selection.input, "{}"), [&](TaskOutcome result) {
        duplicate.set_value(std::move(result));
    });
    EXPECT_EQ(rejected.get().Code(), ExecutionCode::kNotDispatched);
    EXPECT_EQ(executions.load(), 1);
    task.reset();
}

TEST_P(PluginRuntimeTest, InlineBoundaryKeepsPreparedResultWithoutPublishingData)
{
    const std::string bytes(payload::kInlineBytes, 'x');
    Build([bytes] { return ExecutorOutcome::Succeeded(bytes, "内联结果消息"); });
    auto invocation = Invocation();
    const auto target = invocation.target;
    const auto result = Execute(std::move(invocation));
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.Bytes(), bytes);
    EXPECT_EQ(result.message, "内联结果消息");
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.Schema().id, "echo.output");
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.Schema().version, 1U);
    EXPECT_EQ(
        std::get<ExecutionSuccess>(result.value).result.Schema().encoding,
        execution_contract::PayloadEncoding::kProtobuf
    );
    if (const auto& receipt = std::get<ExecutionSuccess>(result.value).receipt; !receipt.pluginInstanceId.empty()) {
        EXPECT_EQ(receipt.target, target);
        EXPECT_EQ(receipt.operation, "echo.copy");
        EXPECT_EQ(receipt.pluginInstanceId, m_options.instanceId);
    } else {
        ADD_FAILURE() << "成功结果缺少实际执行回执";
    }
    EXPECT_EQ(m_options.files->Snapshot().entries, 0U);
    EXPECT_EQ(m_options.files->Snapshot().usedBytes, 0U);
}

TEST_P(PluginRuntimeTest, LargeOwnedResultAndTrackerCommitTheSameFinalResult)
{
    Build([] { return ExecutorOutcome::Succeeded(std::string(payload::kInlineBytes + 1, 'x')); });
    auto invocation = Invocation();
    const auto taskId = m_taskId;
    const auto result = Execute(std::move(invocation));
    EXPECT_TRUE(result.IsSucceeded());
    EXPECT_GT(std::get<ExecutionSuccess>(result.value).result.ByteSize(), payload::kInlineBytes);
    const auto state = m_runtime->Find(taskId);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->terminalCode, result.Code());
    EXPECT_EQ(m_options.files->Snapshot().usedBytes, 0U);
}

TEST_P(PluginRuntimeTest, CandidateSchemaMismatchCannotBecomeSuccessfulBusinessResult)
{
    Build([] {
        return ExecutorOutcome::Succeeded({"wrong.output", 1, execution_contract::PayloadEncoding::kProtobuf, "{}"});
    });
    const auto result = Execute(Invocation());
    EXPECT_EQ(result.Code(), ExecutionCode::kInternal);
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_EQ(m_options.files->Snapshot().entries, 0U);
}

TEST_P(PluginRuntimeTest, CandidateFailureRetentionIsSharedByBothMechanisms)
{
    Build([] {
        return ExecutorOutcome::Failed(
            ExecutionCode::kExecutionFailed, std::string(5000, 'm'), std::string(65537, 'd')
        );
    });
    const auto outcome = Execute(Invocation());
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(outcome.message.size(), 4096U);
    EXPECT_TRUE(std::get<execution_contract::ExecutionFailure>(outcome.value).diagnostics.empty());
}

TEST_P(PluginRuntimeTest, IndependentMechanismAdmissionIsRejectedBeforeBusiness)
{
    auto supplied = m_options;
    supplied.admission = std::make_shared<RuntimeAdmission>(64, 2 * 1024 * 1024);
    EXPECT_THROW(Build([] { return ExecutorOutcome::Succeeded("{}"); }, &supplied), std::invalid_argument);
}

TEST_P(PluginRuntimeTest, EmptyMandatoryBindingNeverEntersBusiness)
{
    std::atomic<int> executions{0};
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    invocation.binding = {};
    const auto outcome = Execute(std::move(invocation));
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(outcome.WasNotStarted());
    EXPECT_EQ(executions.load(), 0);
}

TEST(WorkflowContextTest, ProgressUsesTheSameBoundedContractAsTheTracker)
{
    std::size_t delivered = 0;
    WorkflowContext context(
        [](auto, auto, auto) { return std::vector<ExecutionOutcome>{}; }, [] { return false; },
        [&](WorkflowProgress) { ++delivered; }
    );
    EXPECT_NO_THROW(context.ReportProgress({std::string(128, 's'), 1, 1}));
    EXPECT_NO_THROW(context.ReportProgress({"unknown-total", 2, 0}));
    EXPECT_THROW(context.ReportProgress({"", 0, 0}), std::invalid_argument);
    EXPECT_THROW(context.ReportProgress({std::string(129, 's'), 1, 1}), std::invalid_argument);
    EXPECT_THROW(context.ReportProgress({"step", 2, 1}), std::invalid_argument);
    EXPECT_EQ(delivered, 2U);
}

TEST(ExecutionTrackerTest, ReturnedLeaseDoesNotAllowClosingTheReportChannel)
{
    auto tracker = std::make_shared<ExecutionTracker>();
    auto lease = tracker->Admit("tail", "root", "node");
    lease->Complete(ExecutionCode::kSucceeded);
    lease->Returned();
    EXPECT_FALSE(tracker->WaitReportsDrained(std::chrono::steady_clock::now()));
    lease.reset();
    EXPECT_TRUE(tracker->WaitReportsDrained(std::chrono::steady_clock::now()));
}

TEST_P(PluginRuntimeTest, AuthorizationShortenedDeadlineNeverEntersBusiness)
{
    std::atomic<int> calls{0};
    m_options.authorize = [](auto& invocation) {
        invocation.remainingTimeoutMs = 0;
        return std::optional<ExecutionOutcome>{};
    };
    Build([&calls] {
        ++calls;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    const auto taskId = m_taskId;
    const auto result = Execute(std::move(invocation));
    EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(result.WasNotStarted());
    EXPECT_EQ(calls.load(), 0);
    const auto state = m_runtime->Find(taskId);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->terminalCode, result.Code());
}

TEST_P(PluginRuntimeTest, StopWaitsForFinalExitReportAndKeepsFirstDeadline)
{
    std::promise<void> reportEntered;
    auto entered = reportEntered.get_future();
    std::promise<void> releaseReport;
    auto release = releaseReport.get_future().share();
    std::atomic<bool> reporterReturned{false};
    m_options.executions->SetExitReporter([&](execution_contract::ExecutionState state, const std::string&) {
        EXPECT_EQ(state.phase, execution_contract::ExecutionPhase::kDrained);
        reportEntered.set_value();
        release.wait();
        reporterReturned = true;
        return true;
    });
    Build([] { return ExecutorOutcome::Succeeded("{}"); });
    EXPECT_TRUE(Execute(Invocation()).IsSucceeded());
    const bool reportIsRunning = entered.wait_for(1s) == std::future_status::ready;
    EXPECT_TRUE(reportIsRunning);
    m_runtime->RequestStop();
    const auto firstDeadline = m_options.shutdown->Deadline();
    if (reportIsRunning) {
        EXPECT_FALSE(m_runtime->WaitStopped());
        EXPECT_FALSE(reporterReturned.load());
    }
    m_runtime->RequestStop();
    EXPECT_EQ(m_options.shutdown->Deadline(), firstDeadline);
    releaseReport.set_value();
    const auto drainedBy = std::chrono::steady_clock::now() + 1s;
    bool drained = false;
    do {
        drained = m_runtime->WaitStopped();
        if (!drained) {
            std::this_thread::sleep_for(1ms);
        }
    } while (!drained && std::chrono::steady_clock::now() < drainedBy);
    EXPECT_TRUE(drained);
    EXPECT_TRUE(reporterReturned.load());
    // 报告入口捕获测试局部变量；排空后撤销它，避免越过本测试生命周期。
    m_options.executions->SetExitReporter({});
}

TEST_P(PluginRuntimeTest, RejectedRequestRetainsCompletionCaptureUntilItIsDestroyed)
{
    struct CompletionCapture
    {
        std::promise<void> destroying;
        std::shared_future<void> release;
        ~CompletionCapture()
        {
            destroying.set_value();
            release.wait();
        }
    };
    std::atomic<int> calls{0};
    Build([&] {
        ++calls;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto capture = std::make_shared<CompletionCapture>();
    auto destroying = capture->destroying.get_future();
    std::promise<void> releaseCapture;
    capture->release = releaseCapture.get_future().share();
    std::promise<ExecutionOutcome> completed;
    auto outcome = completed.get_future();
    auto rejected =
        std::async(std::launch::async, [&, capture = std::move(capture), invocation = Invocation()]() mutable {
            m_runtime->Execute(
                GenerateUuidV4(), std::move(invocation), std::chrono::steady_clock::now() + 1s,
                [&, capture = std::move(capture)](ExecutionOutcome result) { completed.set_value(std::move(result)); }
            );
        });
    const bool captureIsDestroying = destroying.wait_for(1s) == std::future_status::ready;
    EXPECT_TRUE(captureIsDestroying);
    m_runtime->RequestStop();
    if (captureIsDestroying) {
        EXPECT_FALSE(m_runtime->WaitStopped());
    }
    releaseCapture.set_value();
    rejected.get();
    EXPECT_EQ(outcome.get().Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_EQ(calls.load(), 0);
    EXPECT_TRUE(m_runtime->WaitStopped());
    EXPECT_EQ(m_options.admission->Snapshot().sessions, 0U);
    EXPECT_EQ(m_options.executions->Snapshot().accepted, 0U);
}
INSTANTIATE_TEST_SUITE_P(ComputeAndWorkflow, PluginRuntimeTest, ::testing::Bool());

TEST(ExecutionTrackerTest, StaleNodeCannotRetainCancelOrInspectCurrentScope)
{
    auto tracker = std::make_shared<ExecutionTracker>();
    const std::string taskId{"task"};
    auto lease = tracker->Admit(taskId);
    ASSERT_TRUE(lease);
    auto stale = taskId;
    stale = "unknown-task";
    EXPECT_FALSE(tracker->Retain(stale));
    EXPECT_FALSE(tracker->Cancel(stale, ExecutionCode::kCancelled));
    EXPECT_FALSE(tracker->Find(stale));
    EXPECT_FALSE(lease->StopRequested());
    EXPECT_EQ(tracker->Retain(taskId), lease);

    ASSERT_TRUE(tracker->Cancel(taskId, ExecutionCode::kCancelled));
    EXPECT_EQ(lease->Complete(ExecutionCode::kSucceeded), ExecutionCode::kCancelled);
    EXPECT_EQ(lease->Complete(ExecutionCode::kExecutionFailed), ExecutionCode::kCancelled);
    lease->Returned();
    lease.reset();
    const auto state = tracker->Find(taskId);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->phase, execution_contract::ExecutionPhase::kDrained);
    EXPECT_EQ(state->terminalCode, ExecutionCode::kCancelled);
}

TEST(ExecutionTrackerTest, LiveExecutionRetainsReporterAndNotifiesDrainWaiter)
{
    auto tracker = std::make_shared<ExecutionTracker>();
    auto lease = tracker->Admit("tail");
    ASSERT_TRUE(lease);
    EXPECT_THROW(tracker->SetExitReporter({}), std::logic_error);
    lease->Returned();
    EXPECT_THROW(tracker->SetExitReporter({}), std::logic_error);
    auto drained = std::async(std::launch::async, [tracker] {
        return tracker->WaitReportsDrained(std::chrono::steady_clock::now() + 1s);
    });
    lease.reset();
    EXPECT_EQ(drained.wait_for(200ms), std::future_status::ready);
    EXPECT_TRUE(drained.get());
    EXPECT_NO_THROW(tracker->SetExitReporter({}));
}

TEST(ExecutionTrackerTest, FailedExitReportRetainsCapacityUntilAcknowledged)
{
    std::atomic<bool> acknowledge{false};
    std::atomic<int> reports{0};
    auto tracker = std::make_shared<ExecutionTracker>(1);
    tracker->SetExitReporter([&](execution_contract::ExecutionState state, const std::string& node) {
        EXPECT_EQ(state.taskId, "first");
        EXPECT_EQ(node, "node");
        ++reports;
        return acknowledge.load();
    });
    auto lease = tracker->Admit("first", "root", "node");
    ASSERT_TRUE(lease);
    lease->Complete(ExecutionCode::kCancelled);
    lease->Returned();
    lease.reset();
    EXPECT_TRUE(tracker->Find("first"));
    EXPECT_EQ(tracker->Snapshot().pendingReports, 1U);
    EXPECT_FALSE(tracker->Admit("second"));
    EXPECT_FALSE(tracker->WaitReportsDrained(std::chrono::steady_clock::now()));
    acknowledge = true;
    EXPECT_TRUE(tracker->WaitReportsDrained(std::chrono::steady_clock::now() + 1s));
    EXPECT_GE(reports.load(), 2);
    tracker->SetExitReporter({});
    EXPECT_TRUE(tracker->Admit("second"));
}

TEST_P(PluginRuntimeTest, FailedFinalReportRetriesWithoutReexecutingBusiness)
{
    std::atomic<bool> acknowledge{false};
    std::atomic<int> executions{0};
    m_options.executions->SetExitReporter([&](execution_contract::ExecutionState, const std::string&) {
        return acknowledge.load();
    });
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    EXPECT_TRUE(Execute(Invocation()).IsSucceeded());
    m_runtime->RequestStop();
    EXPECT_FALSE(m_runtime->WaitStopped());
    const auto deadline = m_options.shutdown->Deadline();
    acknowledge = true;
    EXPECT_TRUE(m_options.executions->WaitReportsDrained(std::chrono::steady_clock::now() + 1s));
    EXPECT_TRUE(m_runtime->WaitStopped());
    EXPECT_EQ(m_options.shutdown->Deadline(), deadline);
    EXPECT_EQ(executions.load(), 1);
    m_options.executions->SetExitReporter({});
}
}  // namespace
}  // namespace dcp::plugin

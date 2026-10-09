#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <thread>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/ChildCallGateway.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "support/ExecutionFixture.h"

namespace dcp::plugin {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class Compute final : public PluginExecutor
{
public:
    explicit Compute(std::function<ExecutionOutcome()> run)
        : m_run(std::move(run))
    {
    }
    ExecutionOutcome Execute(const ExecutionRequest&, const PluginExecutionContext&) override { return m_run(); }

private:
    std::function<ExecutionOutcome()> m_run;
};
class Workflow final : public PluginWorkflowExecutor
{
public:
    explicit Workflow(std::function<ExecutionOutcome()> run)
        : m_run(std::move(run))
    {
    }
    ExecutionOutcome ExecuteWorkflow(const ExecutionRequest&, const WorkflowContext&) override { return m_run(); }

private:
    std::function<ExecutionOutcome()> m_run;
};

class PluginRuntimeTest : public ::testing::TestWithParam<bool>
{
protected:
    void SetUp() override
    {
        m_options.descriptor = test::TestDescriptor();
        m_options.descriptor.operations.front().kind =
            GetParam() ? PluginOperationKind::kWorkflow : PluginOperationKind::kCompute;
        m_options.instanceId = GenerateUuidV4();
        m_options.instanceName = "统一入口测试";
        m_options.policy = {MakePluginAdvertisement(m_options.descriptor).enabledOperations, 64};
        m_options.executions = std::make_shared<ExecutionTracker>();
        m_options.admission = std::make_shared<RuntimeAdmission>(64, 2 * 1024 * 1024);
        m_options.activity = std::make_shared<RuntimeActivity>(1);
        m_options.shutdown = std::make_shared<PluginShutdown>();
        m_options.authorize = [](auto&) { return std::optional<ExecutionOutcome>{}; };
        m_directory = std::filesystem::temp_directory_path() / ("dcp-unified-runtime-" + GenerateUuidV4());
        data::ProducerDataOptions storage;
        storage.storage.directory = m_directory;
        storage.storage.maxTotalBytes = 2 * 1024 * 1024;
        storage.storage.maxResultBytes = 1024 * 1024;
        storage.storage.minFreeBytes = 0;
        m_options.dataStore = std::make_shared<data::ProducerDataStore>(m_options.instanceId, storage);
    }
    void TearDown() override
    {
        if (m_runtime) {
            m_options.dataStore->Close();
            m_runtime->RequestStop();
            EXPECT_TRUE(m_runtime->WaitStopped());
            m_runtime.reset();
        }
        m_options.dataStore.reset();
        std::filesystem::remove_all(m_directory);
    }
    void Build(std::function<ExecutionOutcome()> run)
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
        m_runtime = std::make_unique<PluginRuntime>(std::move(computeRuntime), std::move(workflowRuntime), m_options);
    }
    execution_contract::ExecutionInvocation Invocation()
    {
        auto value = test::TestInvocation("{}");
        value.maxResultBytes = 1024 * 1024;
        value.remainingTimeoutMs = 1000;
        m_scope = execution_contract::TaskScope{
            "root",
            "root",
            {},
            GenerateUuidV4(),
            GenerateUuidV4(),
            GenerateUuidV4(),
            m_options.instanceId,
            m_options.descriptor.operations.front().kind,
            0
        };
        value.request.scope = m_scope;
        return value;
    }
    ExecutionOutcome Execute(execution_contract::ExecutionInvocation invocation)
    {
        std::promise<ExecutionOutcome> result;
        auto future = result.get_future();
        m_runtime->Execute(
            m_options.instanceId, std::move(invocation), std::chrono::steady_clock::now() + 1s,
            [&result](ExecutionOutcome outcome) { result.set_value(std::move(outcome)); }
        );
        return future.get();
    }
    PluginRuntimeOptions m_options;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::filesystem::path m_directory;
    execution_contract::TaskScope m_scope;
};

TEST_P(PluginRuntimeTest, InlineBoundaryKeepsPreparedResultWithoutPublishingData)
{
    const std::string bytes(data::kInlineBytes, 'x');
    Build([bytes] { return ExecutionOutcome::Succeeded(bytes, "内联结果消息"); });
    m_options.dataStore->Close();
    auto invocation = Invocation();
    const auto target = invocation.target;
    const auto result = Execute(std::move(invocation));
    ASSERT_TRUE(result.IsSucceeded()) << result.Message();
    EXPECT_TRUE(result.Result().IsInline());
    EXPECT_EQ(result.ResultData(), bytes);
    EXPECT_EQ(result.Message(), "内联结果消息");
    EXPECT_EQ(result.Result().schemaId, "echo.output");
    EXPECT_EQ(result.Result().schemaVersion, 1U);
    EXPECT_EQ(result.Result().encoding, execution_contract::PayloadEncoding::kProtobuf);
    if (const auto& receipt = result.Receipt()) {
        EXPECT_EQ(receipt->target, target);
        EXPECT_EQ(receipt->operation, "echo.copy");
        EXPECT_EQ(receipt->pluginInstanceId, m_options.instanceId);
    } else {
        ADD_FAILURE() << "成功结果缺少实际执行回执";
    }
    EXPECT_EQ(m_options.dataStore->Snapshot().objects, 0U);
    EXPECT_EQ(m_options.dataStore->Snapshot().storage.usedBytes, 0U);
}

TEST_P(PluginRuntimeTest, OutputPublicationFailureAndTrackerCommitTheSameFinalResult)
{
    Build([] { return ExecutionOutcome::Succeeded(std::string(data::kInlineBytes + 1, 'x')); });
    m_options.dataStore->Close();
    auto invocation = Invocation();
    const auto scope = m_scope;
    const auto result = Execute(std::move(invocation));
    EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
    const auto state = m_runtime->Find(scope);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->terminalCode, result.Code());
    EXPECT_EQ(m_options.dataStore->Snapshot().storage.usedBytes, 0U);
}

TEST_P(PluginRuntimeTest, ForeignInstanceReceiptCannotBecomeSuccessfulBusinessResult)
{
    const auto target = test::TestInvocation().target;
    Build([target] {
        return ExecutionOutcome::Succeeded(
            {"echo.output", 1, execution_contract::PayloadEncoding::kProtobuf, "{}"}, {},
            execution_contract::ExecutionReceipt{target, "echo.copy", GenerateUuidV4()}
        );
    });
    auto invocation = Invocation();
    const auto scope = m_scope;
    const auto result = Execute(std::move(invocation));
    EXPECT_EQ(result.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(result.ExecutionMayContinue());
    const auto state = m_runtime->Find(scope);
    if (!state) {
        FAIL() << "缺少准确执行记录";
        return;
    }
    EXPECT_EQ(state->terminalCode, result.Code());
}

TEST_P(PluginRuntimeTest, ExecutorCannotBypassOwnedOutputPublicationWithDataReference)
{
    const data::DataReference reference{
        GenerateUuidV4(),
        GenerateUuidV4(),
        GenerateUuidV4(),
        "echo.output",
        1,
        execution_contract::PayloadEncoding::kProtobuf,
        100,
        std::string(64, 'a')
    };
    Build([reference] {
        return ExecutionOutcome::Succeeded({"echo.output", 1, execution_contract::PayloadEncoding::kProtobuf, reference}
        );
    });
    auto invocation = Invocation();
    const auto scope = m_scope;
    const auto result = Execute(std::move(invocation));
    EXPECT_EQ(result.Code(), ExecutionCode::kInternal);
    const auto state = m_runtime->Find(scope);
    if (!state) {
        FAIL() << "缺少准确执行记录";
        return;
    }
    EXPECT_EQ(state->terminalCode, result.Code());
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
        return ExecutionOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    const auto scope = m_scope;
    const auto result = Execute(std::move(invocation));
    EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(result.WasNotStarted());
    EXPECT_EQ(calls.load(), 0);
    const auto state = m_runtime->Find(scope);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->terminalCode, result.Code());
}

TEST_P(PluginRuntimeTest, DataReadFailureNeverEntersBusinessAndReleasesOwnedInput)
{
    std::atomic<int> calls{0};
    m_options.readData = [](const auto&, const auto&, auto, auto) -> data::DataReadResult {
        return data::DataFailure{"测试数据直取失败"};
    };
    Build([&calls] {
        ++calls;
        return ExecutionOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    invocation.request.input.body = data::DataReference{
        m_scope.nodeInstanceId,
        GenerateUuidV4(),
        GenerateUuidV4(),
        "echo.input",
        1,
        execution_contract::PayloadEncoding::kProtobuf,
        100,
        std::string(64, 'a')
    };
    const auto scope = m_scope;
    const auto result = Execute(std::move(invocation));
    EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_TRUE(result.WasNotStarted());
    EXPECT_EQ(calls.load(), 0);
    EXPECT_EQ(m_options.admission->Snapshot().inputBytes, 0U);
    const auto state = m_runtime->Find(scope);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->terminalCode, result.Code());
    EXPECT_EQ(state->phase, execution_contract::ExecutionPhase::kDrained);
}

TEST_P(PluginRuntimeTest, StopWaitsForFinalExitReportAndKeepsFirstDeadline)
{
    std::promise<void> reportEntered;
    auto entered = reportEntered.get_future();
    std::promise<void> releaseReport;
    auto release = releaseReport.get_future().share();
    std::atomic<bool> reporterReturned{false};
    m_options.executions->SetExitReporter([&](execution_contract::ExecutionState state) {
        EXPECT_EQ(state.phase, execution_contract::ExecutionPhase::kDrained);
        reportEntered.set_value();
        release.wait();
        reporterReturned = true;
    });
    Build([] { return ExecutionOutcome::Succeeded("{}"); });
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
        return ExecutionOutcome::Succeeded("{}");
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
    const execution_contract::TaskScope scope{
        "root", "task", "root", "scope", "control", "current-node", "plugin", PluginOperationKind::kCompute, 1
    };
    auto lease = tracker->Admit(scope);
    ASSERT_TRUE(lease);
    auto stale = scope;
    stale.nodeInstanceId = "previous-node";
    EXPECT_FALSE(tracker->Retain(stale));
    EXPECT_FALSE(tracker->Cancel(stale, ExecutionCode::kCancelled));
    EXPECT_FALSE(tracker->Find(stale));
    EXPECT_FALSE(lease->StopRequested());
    EXPECT_EQ(tracker->Retain(scope), lease);

    ASSERT_TRUE(tracker->Cancel(scope, ExecutionCode::kCancelled));
    EXPECT_EQ(lease->Complete(ExecutionCode::kSucceeded), ExecutionCode::kCancelled);
    EXPECT_EQ(lease->Complete(ExecutionCode::kExecutionFailed), ExecutionCode::kCancelled);
    lease->Returned();
    lease.reset();
    const auto state = tracker->Find(scope);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->phase, execution_contract::ExecutionPhase::kDrained);
    EXPECT_EQ(state->terminalCode, ExecutionCode::kCancelled);
}

TEST(ChildCallGatewayTest, ZeroByteLogicalReplyRetainsParentUntilCommunicationCaptureExits)
{
    auto tracker = std::make_shared<ExecutionTracker>();
    const execution_contract::TaskScope parent{
        "root", "root", {}, "parent", "control", "node", "plugin", PluginOperationKind::kWorkflow, 0
    };
    auto parentLease = tracker->Admit(parent);
    data::ProducerDataOptions options;
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-zero-child-" + GenerateUuidV4());
    options.storage.directory = directory;
    options.storage.minFreeBytes = 0;
    auto store = std::make_shared<data::ProducerDataStore>(GenerateUuidV4(), options);
    execution_contract::ExecutionDone communication;
    int delivered = 0;
    {
        ChildCallGateway gateway(
            [&communication](auto invocation, auto done) {
                EXPECT_EQ(invocation.request.input.ByteSize(), 0U);
                communication = std::move(done);
                return WorkflowCancellation{};
            },
            {}, store, tracker
        );
        auto invocation = test::TestInvocation({});
        invocation.callerScope = parent;
        gateway.Invoke(std::move(invocation), [&delivered](ExecutionOutcome) { ++delivered; });
        parentLease.reset();
        communication(ExecutionOutcome::Succeeded("{}"));
        EXPECT_EQ(delivered, 1);
        EXPECT_EQ(tracker->Snapshot().drained, 0U);
    }
    communication = {};
    EXPECT_EQ(tracker->Snapshot().drained, 1U);
    store.reset();
    std::filesystem::remove_all(directory);
}
}  // namespace
}  // namespace dcp::plugin

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "../AbiTestFixture.h"
#include "../PluginTestFixture.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/api/PluginContextPorts.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "support/ExecutionFixture.h"
#include "support/NativeTaskTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/ScopeExit.h"
#include "transport/TaskExecution.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;
namespace {
constexpr std::size_t kSampleBytes = 64 * 1024;
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

class PluginRuntimeTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_publication = test::TestDescriptor();
        m_options.configuration.execution = test_fixture::Configuration(m_publication);
        m_options.configuration.instanceId = GenerateUuidV4();
        m_options.configuration.instanceName = "统一入口测试";
        m_options.configuration.execution.maxLiveSessions = 64;
        m_options.configuration.execution.maxRetainedInputBytes = 2 * 1024 * 1024;
        m_options.configuration.execution.maxCallInputBytes = 2 * 1024 * 1024;
        m_options.configuration.execution.executionTimeout = 0ms;
        m_options.configuration.execution.shutdownTimeout = 40ms;
        m_options.shutdown = std::make_shared<PluginShutdown>();
        m_options.authorize = [](const auto&, auto&) { return std::optional<ExecutionOutcome>{}; };
        m_directory = std::filesystem::temp_directory_path() / ("dcp-unified-runtime-" + GenerateUuidV4());
        storage::FileStoreOptions storage;
        storage.directory = m_directory;
        storage.maxTotalSize = 2 * 1024 * 1024;
        storage.maxFileSize = 1024 * 1024;
        storage.minFreeSize = 0;
        m_options.files = std::make_shared<storage::FileStore>(storage);
    }
    void TearDown() override
    {
        if (m_runtime) {
            m_runtime->RequestStop();
            test::RequireTestDrain(m_runtime->WaitStopped(), "统一运行时夹具");
            m_runtime.reset();
        }
        m_options.files.reset();
        std::filesystem::remove_all(m_directory);
    }
    void Build(std::function<ExecutorOutcome()> run, const PluginRuntimeOptions* supplied = nullptr)
    {
        BuildInput([run = std::move(run)](const dcp_plugin_call&) { return run(); }, supplied);
    }
    void BuildInput(
        std::function<ExecutorOutcome(const dcp_plugin_call&)> run, const PluginRuntimeOptions* supplied = nullptr
    )
    {
        auto plugin = test_fixture::MakeAbiPlugin(
            m_publication,
            [run = std::move(run)](const dcp_plugin_call& call, dcp_plugin_buffer& output) {
                auto candidate = run(call);
                call.emit(call.user, DCP_PLUGIN_MESSAGE, Borrow(candidate.message));
                if (auto* success = std::get_if<ExecutorSuccess>(&candidate.value)) {
                    return test_fixture::ReturnBytes(output, std::move(success->result));
                }
                return static_cast<int32_t>(DCP_PLUGIN_FAILED);
            }
        );
        BuildRuntime(std::move(plugin), supplied);
    }
    void BuildRuntime(std::shared_ptr<AbiPlugin> plugin, const PluginRuntimeOptions* supplied)
    {
        auto options = supplied ? *supplied : m_options;
        if (!options.invokeTask) {
            options.invokeTask = [](auto, auto, auto, auto done) {
                done(TaskOutcome::Failed(ExecutionCode::kUnavailable, "测试未装配子调用"));
                return WorkflowCancellation{};
            };
        }
        m_runtime = std::make_unique<PluginRuntime>(std::move(plugin), std::move(options));
    }
    dcp::BoundExecution Invocation()
    {
        auto value = test::TestInvocation("{}");
        value.deadline = std::chrono::steady_clock::now() + 1s;
        m_taskId = GenerateUuidV4();
        value.assignment.binding.taskId = m_taskId;
        value.assignment.binding.rootTaskId = m_taskId;
        value.assignment.binding.pluginInstanceId = m_options.configuration.instanceId;
        value.assignment.binding.nodeInstanceId = "11111111-1111-4111-8111-111111111111";
        value.assignment.binding.controlInstanceId = "22222222-2222-4222-8222-222222222222";
        return value;
    }
    ExecutionOutcome Execute(dcp::BoundExecution invocation)
    {
        std::promise<ExecutionOutcome> result;
        auto future = result.get_future();
        auto metadata = invocation.assignment;
        auto done =
            test::ExecutionResultAdapter([&result](ExecutionOutcome outcome) { result.set_value(std::move(outcome)); });
        done(ExecuteTask(std::move(metadata), std::move(invocation.input), invocation.deadline));
        return future.get();
    }
    TaskOutcome ExecuteTask(
        execution_contract::ExecutionAssignment metadata, payload::Payload input,
        std::chrono::steady_clock::time_point deadline
    )
    {
        auto result = std::make_shared<std::promise<TaskOutcome>>();
        auto future = result->get_future();
        auto prepared = m_runtime->PrepareTask(std::move(metadata), input.ByteSize(), deadline);
        if (auto* failure = std::get_if<TaskOutcome>(&prepared)) {
            return std::move(*failure);
        }
        std::get<std::shared_ptr<PluginRuntime::Task>>(prepared)->Execute(
            std::move(input), [result](TaskOutcome outcome) { result->set_value(std::move(outcome)); }
        );
        if (future.wait_for(2s) != std::future_status::ready) {
            ADD_FAILURE() << "正式运行时没有在任务期限后交付完成通知";
            return TaskOutcome::Failed(ExecutionCode::kTimeout, "运行时测试等待任务完成超时");
        }
        return future.get();
    }
    payload::Payload FileInput(const std::string& bytes)
    {
        storage::FileStoreOptions options;
        options.directory = m_directory / "input";
        options.minFreeSize = 0;
        storage::FileStore files(options);
        auto received =
            payload::PayloadReceiver::Begin(bytes.size(), bytes.size(), files, payload::PayloadResidence::kCold);
        auto& receiver = std::get<payload::PayloadReceiver>(received);
        EXPECT_FALSE(receiver.Write(bytes));
        auto result = receiver.Finish();
        return std::get<payload::Payload>(std::move(result));
    }
    PluginAdvertisement m_publication;
    PluginRuntimeOptions m_options;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::filesystem::path m_directory;
    std::string m_taskId;
};

TEST_F(PluginRuntimeTest, MultipleOperationsUseOnePreparedInputAndSessionBudget)
{
    auto& definition = m_publication;
    auto alternate = definition.contract.operations.front();
    alternate.name = "echo.alternate";
    definition.contract.operations.push_back(alternate);
    auto& configuration = m_options.configuration.execution;
    configuration.author.operations.push_back(
        {alternate, definition.publishedLimits.maxInputBytes, definition.publishedLimits.maxResultBytes}
    );
    configuration.maxLiveSessions = 1;
    Build([] { return ExecutorOutcome::Succeeded("{}"); });
    auto firstCall = Invocation();
    auto first = m_runtime->PrepareTask(firstCall.assignment, 2, firstCall.deadline);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(first));
    auto secondCall = Invocation();
    secondCall.assignment.selection.operation = alternate.name;
    auto refused = m_runtime->PrepareTask(secondCall.assignment, 2, secondCall.deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(refused));
    EXPECT_EQ(std::get<TaskOutcome>(refused).Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 1U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 2U);
    std::get<std::shared_ptr<PluginRuntime::Task>>(first).reset();

    // 被拒绝的 taskId 不复用；释放首项后另一执行机制可接纳新的准确任务。
    secondCall = Invocation();
    secondCall.assignment.selection.operation = alternate.name;
    auto second = m_runtime->PrepareTask(secondCall.assignment, 2, secondCall.deadline);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(second));
    std::get<std::shared_ptr<PluginRuntime::Task>>(second).reset();
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 0U);
}

TEST_F(PluginRuntimeTest, NativeLargeResultBelongsToCallerWithoutPublication)
{
    const std::string bytes(kSampleBytes + 1, 'r');
    Build([bytes] { return ExecutorOutcome::Succeeded(bytes); });
    auto invocation = Invocation();
    auto metadata = invocation.assignment;
    auto result = ExecuteTask(metadata, payload::Payload("{}"), invocation.deadline);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    auto& success = std::get<TaskSuccess>(result.value);
    EXPECT_EQ(success.receipt.pluginInstanceId, m_options.configuration.instanceId);
    EXPECT_EQ(m_options.files->Snapshot().entries, 0U);
    m_runtime->RequestStop();
    ASSERT_TRUE(m_runtime->WaitStopped());
    m_runtime.reset();
    auto body = std::move(success.result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(body));
    EXPECT_EQ(std::get<std::string>(body), bytes);
}

TEST_F(PluginRuntimeTest, NativeFileInputIsOwnedByTheUnifiedMechanism)
{
    const std::string bytes(kSampleBytes + 1, 'i');
    BuildInput([&bytes](const dcp_plugin_call& request) {
        EXPECT_EQ(View(request.input), bytes);
        return ExecutorOutcome::Succeeded("ok");
    });
    auto invocation = Invocation();
    auto metadata = invocation.assignment;
    auto input = FileInput(bytes);
    ASSERT_FALSE(input.IsMemory());
    auto result = ExecuteTask(metadata, std::move(input), invocation.deadline);
    EXPECT_TRUE(result.IsSucceeded()) << result.message;
}

TEST_F(PluginRuntimeTest, ParsedInputLengthAboveFixedOperationLimitNeverReservesOrExecutes)
{
    std::atomic<int> executions{0};
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    auto metadata = invocation.assignment;
    auto prepared = m_runtime->PrepareTask(
        metadata, m_options.configuration.execution.author.operations.front().maxInputBytes + 1,
        std::chrono::steady_clock::now() + 1s
    );
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(prepared));
    const auto& result = std::get<TaskOutcome>(prepared);
    EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(result.WasNotStarted());
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(executions.load(), 0);
}

TEST_F(PluginRuntimeTest, NativeFileMaterializationDoesNotChargeFileLengthAsMemoryTwice)
{
    std::atomic<int> executions{0};
    const std::string bytes(kSampleBytes + 1, 'i');
    m_options.configuration.execution.maxRetainedInputBytes = bytes.size();
    m_options.configuration.execution.maxCallInputBytes = bytes.size();
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    auto metadata = invocation.assignment;
    auto input = FileInput(bytes);
    const auto result = ExecuteTask(metadata, std::move(input), invocation.deadline);
    EXPECT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(executions.load(), 1);
}

TEST_F(PluginRuntimeTest, PreparedTaskReservesInputAndSessionBeforeReceivingAndReturnsThemOnAbandon)
{
    Build([] { return ExecutorOutcome::Succeeded("{}"); });
    auto invocation = Invocation();
    auto metadata = invocation.assignment;
    auto prepared = m_runtime->PrepareTask(metadata, 2, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    auto task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 1U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 2U);
    task.reset();
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 0U);
    const auto state = m_runtime->Find(metadata.binding.taskId);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->phase, execution_contract::ExecutionPhase::kDrained);
    EXPECT_EQ(state->terminalCode, ExecutionCode::kNotDispatched);
}

TEST_F(PluginRuntimeTest, PreparationCapacityFailureDrainsOnlyItsOwnExecutionRecord)
{
    m_options.configuration.execution.maxRetainedInputBytes = 2;
    m_options.configuration.execution.maxCallInputBytes = 2;
    std::atomic<int> executions{0};
    std::atomic<int> claims{0};
    m_options.authorize = [&](const auto&, auto&) {
        ++claims;
        return std::optional<ExecutionOutcome>{};
    };
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto first = Invocation();
    auto prepared = m_runtime->PrepareTask(first.assignment, 2, first.deadline);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    auto retained = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
    auto second = Invocation();
    auto rejected = m_runtime->PrepareTask(second.assignment, 1, second.deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(rejected));
    const auto& failure = std::get<TaskOutcome>(rejected);
    EXPECT_EQ(failure.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(failure.WasNotStarted());
    EXPECT_EQ(claims.load(), 0);
    EXPECT_EQ(executions.load(), 0);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 1U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 2U);
    const auto failedState = m_runtime->Find(second.assignment.binding.taskId);
    if (!failedState) {
        ADD_FAILURE() << "准备拒绝未保留执行记录";
        return;
    }
    EXPECT_EQ(failedState->phase, execution_contract::ExecutionPhase::kDrained);
    EXPECT_EQ(failedState->terminalCode, ExecutionCode::kUnavailable);
    const auto retainedState = m_runtime->Find(first.assignment.binding.taskId);
    if (!retainedState) {
        ADD_FAILURE() << "另一任务的准备拒绝丢失了原记录";
        return;
    }
    EXPECT_EQ(retainedState->phase, execution_contract::ExecutionPhase::kAccepted);
    EXPECT_FALSE(retainedState->terminalCode);
    retained.reset();
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 0U);
    const auto abandoned = m_runtime->Find(first.assignment.binding.taskId);
    if (!abandoned) {
        ADD_FAILURE() << "准备放弃未保留执行退出记录";
        return;
    }
    EXPECT_EQ(abandoned->phase, execution_contract::ExecutionPhase::kDrained);
    EXPECT_EQ(abandoned->terminalCode, ExecutionCode::kNotDispatched);
}

TEST_F(PluginRuntimeTest, DuplicatePreparationDoesNotCompleteOrReleaseTheOriginalTask)
{
    std::atomic<int> executions{0};
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    auto prepared = m_runtime->PrepareTask(invocation.assignment, 2, invocation.deadline);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    auto original = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
    auto duplicate = m_runtime->PrepareTask(invocation.assignment, 2, invocation.deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(duplicate));
    EXPECT_EQ(std::get<TaskOutcome>(duplicate).Code(), ExecutionCode::kNotDispatched);
    EXPECT_TRUE(std::get<TaskOutcome>(duplicate).WasNotStarted());
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 1U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 2U);
    const auto state = m_runtime->Find(invocation.assignment.binding.taskId);
    if (!state) {
        ADD_FAILURE() << "重复准备丢失了原执行记录";
        return;
    }
    EXPECT_EQ(state->phase, execution_contract::ExecutionPhase::kAccepted);
    EXPECT_FALSE(state->terminalCode);
    std::promise<TaskOutcome> completion;
    auto result = completion.get_future();
    original->Execute(payload::Payload("{}"), [&](TaskOutcome outcome) { completion.set_value(std::move(outcome)); });
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(executions.load(), 1);
    original.reset();
}

TEST_F(PluginRuntimeTest, PreparedTaskTransfersOneReservationAndRejectsDuplicateInput)
{
    std::atomic<int> executions{0};
    BuildInput([&](const dcp_plugin_call& request) {
        EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 1U);
        EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, request.input.size);
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    auto metadata = invocation.assignment;
    auto prepared = m_runtime->PrepareTask(metadata, 2, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    auto task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
    std::promise<TaskOutcome> completed;
    auto ready = completed.get_future();
    task->Execute(payload::Payload("{}"), [&](TaskOutcome result) { completed.set_value(std::move(result)); });
    EXPECT_TRUE(ready.get().IsSucceeded());
    std::promise<TaskOutcome> duplicate;
    auto rejected = duplicate.get_future();
    task->Execute(payload::Payload("{}"), [&](TaskOutcome result) { duplicate.set_value(std::move(result)); });
    EXPECT_EQ(rejected.get().Code(), ExecutionCode::kNotDispatched);
    EXPECT_EQ(executions.load(), 1);
    task.reset();
}

TEST_F(PluginRuntimeTest, PreparedContractCarriesTheSelectedOperationWithoutClaimingExecution)
{
    auto firstOperation = m_publication.contract.operations.front();
    auto alternate = firstOperation;
    alternate.name = "echo.large";
    alternate.inputEncoding = PayloadEncoding::kBinary;
    alternate.outputEncoding = PayloadEncoding::kBinary;
    alternate.outputEncodings = {PayloadEncoding::kBinary};
    m_publication.contract.operations.push_back(alternate);
    m_options.configuration.execution.author.operations = {{firstOperation, 2, 5}, {alternate, 3, 9}};
    std::atomic<int> claims{0};
    m_options.authorize = [&](const auto&, auto&) {
        ++claims;
        return std::optional<ExecutionOutcome>{};
    };
    BuildInput([](const dcp_plugin_call&) { return ExecutorOutcome::Succeeded("123456"); });

    auto first = Invocation();
    auto second = Invocation();
    second.assignment.selection.operation = alternate.name;
    second.assignment.selectedOutputEncoding = alternate.outputEncoding;
    auto firstPrepared = m_runtime->PrepareTask(first.assignment, 2, first.deadline);
    auto secondPrepared = m_runtime->PrepareTask(second.assignment, 2, second.deadline);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(firstPrepared));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(secondPrepared));
    auto firstTask = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(firstPrepared));
    auto secondTask = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(secondPrepared));
    const auto firstContract = firstTask->Contract();
    const auto secondContract = secondTask->Contract();
    EXPECT_EQ(firstContract.selection, first.assignment.selection);
    EXPECT_EQ(firstContract.inputEncoding, firstOperation.inputEncoding);
    EXPECT_EQ(firstContract.outputEncoding, firstOperation.outputEncoding);
    EXPECT_EQ(firstContract.request.maxInputSize, 2U);
    EXPECT_EQ(firstContract.request.maxResultSize, 5U);
    EXPECT_EQ(secondContract.selection, second.assignment.selection);
    EXPECT_EQ(secondContract.inputEncoding, PayloadEncoding::kBinary);
    EXPECT_EQ(secondContract.outputEncoding, PayloadEncoding::kBinary);
    EXPECT_EQ(secondContract.request.maxInputSize, 3U);
    EXPECT_EQ(secondContract.request.maxResultSize, 9U);
    EXPECT_EQ(secondContract.pluginInstanceId, m_options.configuration.instanceId);
    EXPECT_EQ(claims.load(), 0);

    std::promise<TaskOutcome> firstResult;
    auto firstReady = firstResult.get_future();
    firstTask->Execute(payload::Payload("{}"), [&](TaskOutcome result) { firstResult.set_value(std::move(result)); });
    EXPECT_EQ(firstReady.get().Code(), ExecutionCode::kExecutionFailed);
    std::promise<TaskOutcome> secondResult;
    auto secondReady = secondResult.get_future();
    secondTask->Execute(payload::Payload("{}"), [&](TaskOutcome result) { secondResult.set_value(std::move(result)); });
    auto outcome = secondReady.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<TaskSuccess>(outcome.value).resultEncoding, PayloadEncoding::kBinary);
    EXPECT_EQ(claims.load(), 2);
    firstTask.reset();
    secondTask.reset();
}

TEST_F(PluginRuntimeTest, StaleInstanceIsRejectedBeforeReservingOrExecuting)
{
    std::atomic<int> executions{0};
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    auto metadata = invocation.assignment;
    metadata.binding.pluginInstanceId = GenerateUuidV4();
    auto prepared = m_runtime->PrepareTask(metadata, 2, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(prepared));
    const auto& rejected = std::get<TaskOutcome>(prepared);
    EXPECT_EQ(rejected.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(rejected.WasNotStarted());
    EXPECT_EQ(executions.load(), 0);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 0U);
    EXPECT_FALSE(m_runtime->Find(metadata.binding.taskId));
}

TEST_F(PluginRuntimeTest, ThrowingCompletionStillReleasesThePreparedSession)
{
    Build([] { return ExecutorOutcome::Succeeded("{}"); });
    auto prepared = m_runtime->PrepareTask(Invocation().assignment, 2, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    std::promise<void> completed;
    auto ready = completed.get_future();
    std::atomic<int> notifications{0};
    auto task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
    task->Execute(payload::Payload("{}"), [&](TaskOutcome result) {
        EXPECT_TRUE(result.IsSucceeded());
        ++notifications;
        completed.set_value();
        throw std::runtime_error("测试完成通知异常");
    });
    ASSERT_EQ(ready.wait_for(1s), std::future_status::ready);
    task.reset();
    m_runtime->RequestStop();
    EXPECT_TRUE(m_runtime->WaitStopped());
    EXPECT_EQ(notifications.load(), 1);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 0U);
}

TEST_F(PluginRuntimeTest, InlineBoundaryKeepsPreparedResultWithoutPublishingData)
{
    const std::string bytes(kSampleBytes, 'x');
    Build([bytes] { return ExecutorOutcome::Succeeded(bytes, "内联结果消息"); });
    auto invocation = Invocation();
    const auto target = invocation.assignment.selection.release;
    const auto result = Execute(std::move(invocation));
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultData, bytes);
    EXPECT_EQ(result.message, "内联结果消息");
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultEncoding, execution_contract::PayloadEncoding::kProtobuf);
    if (const auto& receipt = std::get<ExecutionSuccess>(result.value).receipt; !receipt.pluginInstanceId.empty()) {
        EXPECT_EQ(receipt.target, target);
        EXPECT_EQ(receipt.operation, "echo.copy");
        EXPECT_EQ(receipt.pluginInstanceId, m_options.configuration.instanceId);
    } else {
        ADD_FAILURE() << "成功结果缺少实际执行回执";
    }
    EXPECT_EQ(m_options.files->Snapshot().entries, 0U);
    EXPECT_EQ(m_options.files->Snapshot().usedSize, 0U);
}

TEST_F(PluginRuntimeTest, LargeOwnedResultAndTrackerCommitTheSameFinalResult)
{
    Build([] { return ExecutorOutcome::Succeeded(std::string(kSampleBytes + 1, 'x')); });
    auto invocation = Invocation();
    const auto taskId = m_taskId;
    const auto result = Execute(std::move(invocation));
    EXPECT_TRUE(result.IsSucceeded());
    EXPECT_GT(std::get<ExecutionSuccess>(result.value).resultData.size(), kSampleBytes);
    const auto state = m_runtime->Find(taskId);
    ASSERT_TRUE(state);
    if (!state) {
        return;
    }
    EXPECT_EQ(state->terminalCode, result.Code());
    EXPECT_EQ(m_options.files->Snapshot().usedSize, 0U);
}

TEST_F(PluginRuntimeTest, CandidateBytesUseTheRegisteredOutputEncoding)
{
    Build([] { return ExecutorOutcome::Succeeded("{}"); });
    const auto result = Execute(Invocation());
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultEncoding, PayloadEncoding::kProtobuf);
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultData, "{}");
    EXPECT_EQ(m_options.files->Snapshot().entries, 0U);
}

TEST_F(PluginRuntimeTest, AbiFailureAppliesMessageAndDiagnosticLimits)
{
    auto plugin = test_fixture::MakeAbiPlugin(m_publication, [](const dcp_plugin_call& call, dcp_plugin_buffer&) {
        call.emit(call.user, DCP_PLUGIN_MESSAGE, Borrow(std::string(5000, 'm')));
        call.emit(call.user, DCP_PLUGIN_DIAGNOSTICS, Borrow(std::string(65537, 'd')));
        return DCP_PLUGIN_FAILED;
    });
    BuildRuntime(std::move(plugin), nullptr);
    const auto outcome = Execute(Invocation());
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(outcome.message, std::string(4096, 'm'));
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(outcome.value).diagnostics, std::string(65536, 'd'));
}

TEST_F(PluginRuntimeTest, AbiFailureKeepsDiagnosticsExternalCodeAndChildContinuation)
{
    m_options.invokeTask = [](auto, auto, auto, auto done) {
        done(TaskOutcome::Failed(ExecutionCode::kExecutionFailed, "子调用仍可能继续"));
        return WorkflowCancellation{};
    };
    const std::string diagnostics(256, 'd');
    auto plugin =
        test_fixture::MakeAbiPlugin(m_publication, [&diagnostics](const dcp_plugin_call& call, dcp_plugin_buffer&) {
            const dcp_plugin_children children{
                Borrow("test.child"),
                Borrow("run"),
                1,
                1,
                DCP_PLUGIN_COLLECT_ALL,
                nullptr,
                [](void*, uint64_t, dcp_plugin_bytes* input) -> int32_t {
                    *input = Borrow("{}");
                    return DCP_PLUGIN_OK;
                },
                [](void*, uint64_t, const dcp_plugin_child_result* result) -> int32_t {
                    EXPECT_EQ(result->code, DCP_PLUGIN_CHILD_FAILED);
                    EXPECT_NE(result->flags & DCP_PLUGIN_CHILD_MAY_CONTINUE, 0U);
                    return DCP_PLUGIN_OK;
                }
            };
            EXPECT_EQ(call.workflow->invoke(call.user, &children), DCP_PLUGIN_OK);
            call.emit(call.user, DCP_PLUGIN_MESSAGE, Borrow("候选失败说明"));
            call.emit(call.user, DCP_PLUGIN_DIAGNOSTICS, Borrow(diagnostics));
            call.set_external_code(call.user, 73);
            return DCP_PLUGIN_FAILED;
        });
    BuildRuntime(std::move(plugin), nullptr);
    const auto outcome = Execute(Invocation());
    const auto* failure = std::get_if<execution_contract::ExecutionFailure>(&outcome.value);
    ASSERT_NE(failure, nullptr);
    EXPECT_EQ(failure->code, ExecutionCode::kExecutionFailed);
    EXPECT_EQ(failure->diagnostics, diagnostics);
    EXPECT_EQ(failure->externalCode, 73);
    EXPECT_EQ(failure->fact, execution_contract::ExecutionFact::kMayContinue);
    EXPECT_EQ(outcome.message, "候选失败说明");
}

TEST_F(PluginRuntimeTest, AbiResultUsesTheFixedOperationResultLimit)
{
    auto options = m_options;
    for (auto& capability : options.configuration.execution.author.operations) {
        capability.maxResultBytes = 32;
    }
    Build([] { return ExecutorOutcome::Succeeded(std::string(33, 'r')); }, &options);
    EXPECT_EQ(Execute(Invocation()).Code(), ExecutionCode::kExecutionFailed);
}

TEST_F(PluginRuntimeTest, EnabledOperationRequiresItsExecutor)
{
    EXPECT_THROW(PluginRuntime(std::shared_ptr<AbiPlugin>{}, m_options), std::invalid_argument);
}

TEST_F(PluginRuntimeTest, EmptyMandatoryBindingNeverEntersBusiness)
{
    std::atomic<int> executions{0};
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    invocation.assignment.binding = {};
    invocation.assignment.binding.pluginInstanceId = m_options.configuration.instanceId;
    const auto outcome = Execute(std::move(invocation));
    EXPECT_EQ(outcome.Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(outcome.WasNotStarted());
    EXPECT_EQ(executions.load(), 0);
}

TEST(PluginExecutionContextTest, ProgressUsesTheSameBoundedContractAsTheTracker)
{
    std::size_t delivered = 0;
    PluginContextPorts ports{
        [](auto, auto, auto) { return std::vector<ExecutionOutcome>{}; }, [] { return false; },
        [&](WorkflowProgress) { ++delivered; }
    };
    auto context = ports.Bind();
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
    auto lease = tracker->Admit("tail", "node");
    lease->Complete(ExecutionCode::kSucceeded);
    lease->Returned();
    EXPECT_FALSE(tracker->WaitReportsDrained(std::chrono::steady_clock::now()));
    lease.reset();
    EXPECT_TRUE(tracker->WaitReportsDrained(std::chrono::steady_clock::now()));
}

TEST_F(PluginRuntimeTest, TheOriginalExpiredDeadlineNeverEntersBusiness)
{
    auto calls = std::make_shared<std::atomic<int>>(0);
    Build([calls] {
        ++*calls;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    invocation.deadline = std::chrono::steady_clock::now() - 1ms;
    const auto result = Execute(std::move(invocation));
    EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(result.WasNotStarted());
    EXPECT_EQ(calls->load(), 0);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
}

TEST_F(PluginRuntimeTest, AuthorizationShortenedDeadlineNeverEntersBusiness)
{
    std::atomic<int> calls{0};
    m_options.authorize = [](const auto&, auto& deadline) {
        deadline = std::chrono::steady_clock::now();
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

TEST_F(PluginRuntimeTest, StopWaitsForFinalExitReportAndKeepsFirstDeadline)
{
    std::promise<void> reportEntered;
    auto entered = reportEntered.get_future();
    std::promise<void> releaseReport;
    auto release = releaseReport.get_future().share();
    std::atomic<bool> reporterReturned{false};
    m_options.reportExit = [&](execution_contract::ExecutionState state, const std::string&) {
        EXPECT_EQ(state.phase, execution_contract::ExecutionPhase::kDrained);
        reportEntered.set_value();
        release.wait();
        reporterReturned = true;
        return true;
    };
    Build([] { return ExecutorOutcome::Succeeded("{}"); });
    auto result = std::async(std::launch::async, [this] { return Execute(Invocation()); });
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
    EXPECT_TRUE(result.get().IsSucceeded());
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
    // 报告入口捕获测试局部变量；排空后释放运行时，避免捕获越过本测试生命周期。
    m_runtime.reset();
    m_options.reportExit = {};
}

TEST_F(PluginRuntimeTest, RejectedRequestRetainsCompletionCaptureUntilItIsDestroyed)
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
    std::promise<TaskOutcome> completed;
    auto outcome = completed.get_future();
    auto invocation = Invocation();
    auto metadata = invocation.assignment;
    const auto taskId = metadata.binding.taskId;
    auto prepared = m_runtime->PrepareTask(std::move(metadata), 0, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    ASSERT_TRUE(m_runtime->Cancel(taskId, ExecutionCode::kCancelled));
    auto rejected = std::async(
        std::launch::async,
        [&, capture = std::move(capture),
         task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared))]() mutable {
            task->Execute(payload::Payload(std::string{}), [&, capture = std::move(capture)](TaskOutcome result) {
                completed.set_value(std::move(result));
            });
            task.reset();
        }
    );
    const bool captureIsDestroying = destroying.wait_for(1s) == std::future_status::ready;
    EXPECT_TRUE(captureIsDestroying);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 1U);
    EXPECT_EQ(m_runtime->Snapshot().admission.inputSize, 0U);
    m_runtime->RequestStop();
    if (captureIsDestroying) {
        EXPECT_FALSE(m_runtime->WaitStopped());
    }
    releaseCapture.set_value();
    rejected.get();
    EXPECT_EQ(outcome.get().Code(), ExecutionCode::kCancelled);
    EXPECT_EQ(calls.load(), 0);
    EXPECT_TRUE(m_runtime->WaitStopped());
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
    EXPECT_EQ(m_runtime->Snapshot().executions.accepted, 0U);
}

TEST(ExecutionTrackerTest, UnknownTaskCannotCancelOrInspectCurrentTask)
{
    auto tracker = std::make_shared<ExecutionTracker>();
    const std::string taskId{"task"};
    auto lease = tracker->Admit(taskId);
    ASSERT_TRUE(lease);
    auto stale = taskId;
    stale = "unknown-task";
    EXPECT_FALSE(tracker->Cancel(stale, ExecutionCode::kCancelled));
    EXPECT_FALSE(tracker->Find(stale));
    EXPECT_FALSE(lease->StopRequested());
    EXPECT_FALSE(tracker->Admit(taskId));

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
    auto lease = tracker->Admit("first", "node");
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

TEST(ExecutionTrackerTest, NewExitReportRestartsRetriesAfterPreviousReportsDrain)
{
    std::atomic<int> reports{0};
    auto tracker = std::make_shared<ExecutionTracker>(2);
    tracker->SetExitReporter([&](execution_contract::ExecutionState state, const std::string& node) {
        EXPECT_EQ(state.phase, execution_contract::ExecutionPhase::kDrained);
        EXPECT_EQ(node, "node");
        return ++reports % 2 == 0;
    });
    for (int wave = 0; wave < 3; ++wave) {
        auto lease = tracker->Admit("wave-" + std::to_string(wave), "node");
        ASSERT_TRUE(lease);
        lease->Complete(ExecutionCode::kSucceeded);
        lease->Returned();
        lease.reset();
        ASSERT_TRUE(tracker->WaitReportsDrained(std::chrono::steady_clock::now() + 1s));
        EXPECT_EQ(tracker->Snapshot().pendingReports, 0U);
        EXPECT_EQ(reports.load(), 2 * (wave + 1));
    }
    // 第三轮已回收一项已确认历史；重复唤醒与容量回收均不遗留待报告计数。
    EXPECT_EQ(tracker->Snapshot().drained, 2U);
    EXPECT_NO_THROW(tracker->SetExitReporter({}));
}

TEST_F(PluginRuntimeTest, FailedFinalReportRetriesWithoutReexecutingBusiness)
{
    std::atomic<bool> acknowledge{false};
    std::atomic<int> executions{0};
    m_options.reportExit = [&](execution_contract::ExecutionState, const std::string&) { return acknowledge.load(); };
    Build([&] {
        ++executions;
        return ExecutorOutcome::Succeeded("{}");
    });
    EXPECT_TRUE(Execute(Invocation()).IsSucceeded());
    m_runtime->RequestStop();
    EXPECT_FALSE(m_runtime->WaitStopped());
    const auto deadline = m_options.shutdown->Deadline();
    acknowledge = true;
    const auto reportDeadline = std::chrono::steady_clock::now() + 1s;
    while (m_runtime->Snapshot().executions.pendingReports != 0 && std::chrono::steady_clock::now() < reportDeadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(m_runtime->Snapshot().executions.pendingReports, 0U);
    EXPECT_TRUE(m_runtime->WaitStopped());
    EXPECT_EQ(m_options.shutdown->Deadline(), deadline);
    EXPECT_EQ(executions.load(), 1);
    m_runtime.reset();
    m_options.reportExit = {};
}
TEST(PluginRuntimeOwnershipTest, TimedOutRuntimeKeepsTheCompletePluginAliveUntilBusinessReturns)
{
    auto publication = test::TestDescriptor();
    std::promise<void> entered;
    std::promise<void> releaseExecution;
    auto release = releaseExecution.get_future().share();
    auto plugin = test_fixture::MakeAbiPlugin(publication, [&](const dcp_plugin_call&, dcp_plugin_buffer& output) {
        entered.set_value();
        release.wait();
        return test_fixture::ReturnBytes(output, "{}");
    });
    std::weak_ptr<AbiPlugin> lifetime = plugin;
    PluginRuntimeOptions options;
    options.configuration.execution = test_fixture::Configuration(publication);
    options.configuration.execution.executionTimeout = 0ms;
    options.configuration.execution.shutdownTimeout = 10ms;
    options.configuration.instanceId = test::kTestInstanceId;
    options.configuration.instanceName = "所有权测试";
    options.shutdown = std::make_shared<PluginShutdown>();
    options.authorize = [](const auto&, auto&) { return std::optional<ExecutionOutcome>{}; };
    auto runtime = std::make_unique<PluginRuntime>(plugin, options);
    plugin.reset();
    auto invocation = test::TestInvocation();
    invocation.assignment.binding = {
        GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), test::kTestInstanceId
    };
    auto prepared = runtime->PrepareTask(invocation.assignment, 2, std::chrono::steady_clock::now() + 1s);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    std::promise<void> completed;
    std::get<std::shared_ptr<PluginRuntime::Task>>(prepared)->Execute(payload::Payload("{}"), [&](TaskOutcome) {
        completed.set_value();
    });
    std::get<std::shared_ptr<PluginRuntime::Task>>(prepared).reset();
    EXPECT_EQ(entered.get_future().wait_for(1s), std::future_status::ready);
    runtime->RequestStop();
    EXPECT_FALSE(runtime->WaitStopped());
    runtime.reset();
    EXPECT_FALSE(lifetime.expired());
    releaseExecution.set_value();
    EXPECT_EQ(completed.get_future().wait_for(1s), std::future_status::ready);
    const auto releaseDeadline = std::chrono::steady_clock::now() + 1s;
    while (!lifetime.expired() && std::chrono::steady_clock::now() < releaseDeadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_TRUE(lifetime.expired());
}

TEST(PluginRuntimeConfigurationTest, DirectEntryRejectsAlteredOperationAndQueueExpansion)
{
    const auto publication = test::TestDescriptor();
    auto plugin = test_fixture::MakeAbiPlugin(publication, [](const dcp_plugin_call&, dcp_plugin_buffer& output) {
        return test_fixture::ReturnBytes(output, "{}");
    });
    PluginRuntimeOptions options;
    options.configuration.execution = test_fixture::Configuration(publication);
    options.shutdown = std::make_shared<PluginShutdown>();
    options.configuration.execution.author.operations.front().operation.outputEncoding = PayloadEncoding::kBinary;
    options.configuration.execution.author.operations.front().operation.outputEncodings = {PayloadEncoding::kBinary};
    EXPECT_THROW(PluginRuntime(plugin, options), std::invalid_argument);
    options.configuration.execution = test_fixture::Configuration(publication);
    options.configuration.execution.maxQueuedTasks = publication.publishedLimits.maxQueuedTasks + 1;
    EXPECT_THROW(PluginRuntime(plugin, options), std::invalid_argument);
}
}  // namespace
}  // namespace dcp::plugin

namespace dcp::plugin {
namespace {
TEST_F(PluginRuntimeTest, SelectedOutputReachesAuthorAndResultInsteadOfOperationDefault)
{
    auto& operation = m_publication.contract.operations.front();
    operation = {
        operation.name,
        operation.inputEncoding,
        PayloadEncoding::kBinary,
        {PayloadEncoding::kJson, PayloadEncoding::kBinary}
    };
    m_options.configuration.execution.author.operations.front().operation = operation;
    std::atomic<int> calls{0};
    BuildInput([&](const dcp_plugin_call& request) {
        EXPECT_EQ(request.output_encoding, DCP_PLUGIN_JSON);
        ++calls;
        return ExecutorOutcome::Succeeded("{}");
    });
    auto invocation = Invocation();
    invocation.assignment.selectedOutputEncoding = PayloadEncoding::kJson;
    auto prepared = m_runtime->PrepareTask(invocation.assignment, 2, invocation.deadline);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<PluginRuntime::Task>>(prepared));
    auto task = std::get<std::shared_ptr<PluginRuntime::Task>>(std::move(prepared));
    EXPECT_EQ(task->Contract().outputEncoding, PayloadEncoding::kJson);
    std::promise<TaskOutcome> completion;
    auto future = completion.get_future();
    task->Execute(payload::Payload("{}"), [&](TaskOutcome result) { completion.set_value(std::move(result)); });
    auto outcome = future.get();
    ASSERT_TRUE(outcome.IsSucceeded());
    EXPECT_EQ(std::get<TaskSuccess>(outcome.value).resultEncoding, PayloadEncoding::kJson);
    EXPECT_EQ(calls.load(), 1);
    task.reset();
    auto invalid = Invocation();
    invalid.assignment.selectedOutputEncoding = PayloadEncoding::kUnspecified;
    auto missing = m_runtime->PrepareTask(invalid.assignment, 2, invalid.deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(missing));
    EXPECT_EQ(std::get<TaskOutcome>(missing).Code(), ExecutionCode::kInvalidArgument);
    invalid = Invocation();
    invalid.assignment.selectedOutputEncoding = PayloadEncoding::kProtobuf;
    auto rejected = m_runtime->PrepareTask(invalid.assignment, 2, invalid.deadline);
    ASSERT_TRUE(std::holds_alternative<TaskOutcome>(rejected));
    EXPECT_EQ(std::get<TaskOutcome>(rejected).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(calls.load(), 1);
}
}  // namespace
}  // namespace dcp::plugin

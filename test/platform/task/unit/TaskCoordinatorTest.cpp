#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest-spi.h>
#include <gtest/gtest.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "contracts/PluginRegistration.h"
#include "infra/identity/Uuid.h"
#include "node/NodeService.h"
#include "platform/task/TaskTypes.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/InvocationTestSupport.h"
#include "support/NativeTaskTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/ScopeExit.h"
#include "task/TaskCoordinator.h"
#include "transport/TaskExecution.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
TaskStreamChildRequest WithDeadline(TaskStreamChildRequest child, TaskTimePoint deadline)
{
    child.request.deadline = deadline;
    return child;
}
using dcp::BoundExecution;
using execution_contract::ExecutionOutcome;

// Task 消费者自行拥有测试正文；生产接纳接口只接收冻结元数据和输入长度。
struct RootInput
{
    std::string requestId;
    std::string inputData;
    RootSelection selected;
};

RootTaskAdmission PrepareRootAdmission(NodeService& nodes, const RootInput& input, TaskTimePoint deadline)
{
    auto selected = input.selected;
    const auto admission = nodes.CheckAdmission(selected.selection, input.inputData.size());
    if (const auto* operation = std::get_if<PluginOperation>(&admission)) {
        selected.operation = *operation;
        selected.selectedOutputEncoding = ResolveOutputEncoding(*operation, selected.selectedOutputEncoding).value();
    }
    selected.releases = nodes.FreezeReleases();
    return {input.requestId, std::move(selected), deadline, input.inputData.size()};
}

test::ChildInput Child(RootInput input)
{
    BoundExecution bound{
        {input.selected.selection, {}, input.requestId}, payload::Payload(std::move(input.inputData)), {}
    };
    return test::Child(std::move(bound));
}

class TaskCoordinatorTest : public ::testing::Test
{
protected:
    enum class SetupStage
    {
        kDirectoryStarted,
        kNodeRegistered,
        kAdvertisement,
        kCoordinator,
    };
    std::optional<SetupStage> m_failSetupAfter;
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-task-coordinator-" + GenerateUuidV4());
        m_nodes = std::make_unique<NodeService>(NodeServiceOptions{});
        ASSERT_TRUE(m_nodes->Start());
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kDirectoryStarted) << "故意中断夹具装配";
        m_descriptor.publishedLimits = test::kTestPublishedLimits;
        m_descriptor.contract.release.pluginId = "test.task";
        m_descriptor.displayName = "任务授权测试";
        m_descriptor.contract.release.version = "1.0.0";
        m_descriptor.publishedLimits.maxActiveExecutions = 64;
        constexpr auto schema = execution_contract::PayloadEncoding::kJson;
        m_descriptor.contract.operations = {
            {"workflow", schema, schema}, {"compute", schema, schema}, {"compute_other", schema, schema}
        };
        ASSERT_TRUE(m_nodes->RegisterNode(m_endpoint, m_nodeId, 64).accepted);
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kNodeRegistered) << "故意中断夹具装配";
        ASSERT_TRUE(m_nodes
                        ->ApplyReleaseReport(
                            {{m_endpoint, m_nodeId},
                             {{m_pluginId, "127.0.0.1:9501", "任务测试", dcp::test::AdvertisePublication(m_descriptor)}
                             },
                             1}
                        )
                        .accepted);
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kAdvertisement) << "故意中断夹具装配";
        TaskExecutionPort port;
        port = [this](NodeDispatchTarget, BoundExecution invocation, TaskPayloadReceiverFactory, TaskDone done) {
            m_issued.push_back({std::move(invocation), test::TaskResultAdapter(std::move(done))});
        };
        m_tasks = std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port));
        m_nodes->SetCapacityChanged([this] { m_tasks->NotifyCapacityChanged(); });
        ASSERT_FALSE(m_failSetupAfter == SetupStage::kCoordinator) << "故意中断夹具装配";
    }
    void TearDown() override
    {
        if (m_tasks) {
            m_tasks->Close();
        }
        for (auto& issued : m_issued) {
            if (issued.done) {
                auto done = std::move(issued.done);
                done(ExecutionOutcome::Failed(execution_contract::ExecutionCode::kUnavailable, "关闭测试任务"));
            }
        }
        m_issued.clear();
        if (m_nodes) {
            m_nodes->SetCapacityChanged({});
        }
        m_tasks.reset();
        if (m_nodes) {
            m_nodes->Stop();
        }
        m_nodes.reset();
        std::filesystem::remove_all(m_directory);
    }
    RootInput Invocation(const std::string& operation)
    {
        RootInput value;
        value.selected.selection.release = {
            m_descriptor.contract.release.pluginId, m_descriptor.contract.release.version
        };
        value.requestId = GenerateUuidV4();
        value.selected.selection.operation = operation;
        value.selected.maxResultSize = 64 * 1024 * 1024;
        value.inputData = {};
        return value;
    }
    // 测试执行器只保存有界值回调；任务权限始终走正式根与子元数据准入。
    void ExecuteRoot(const std::string& id, RootInput call, execution_contract::ExecutionDone done)
    {
        payload::Payload input(std::move(call.inputData));
        TaskCoordinator::RootExecutionCallbacks callbacks;
        callbacks.done = test::ExecutionResultAdapter(std::move(done));
        const auto dispatched = m_tasks->TryExecuteRoot(id, input, std::move(callbacks));
        EXPECT_TRUE(dispatched);
    }
    void InvokeChild(test::ChildInput invocation, TaskTimePoint deadline, execution_contract::ExecutionDone done)
    {
        auto metadata = std::move(invocation.metadata);
        metadata.request.deadline = deadline;
        const auto parent = std::find_if(m_issued.begin(), m_issued.end(), [&](const auto& issued) {
            return issued.invocation.assignment.binding.taskId == metadata.caller.taskId;
        });
        if (parent != m_issued.end()) {
            const auto& binding = parent->invocation.assignment.binding;
            metadata.caller.pluginInstanceId = binding.pluginInstanceId;
            metadata.caller.nodeInstanceId = binding.nodeInstanceId;
            metadata.controlInstanceId = binding.controlInstanceId;
        }
        metadata.request.inputSize = invocation.input.ByteSize();
        auto prepared = m_tasks->PrepareChildTask(std::move(metadata));
        if (auto* failure = std::get_if<TaskReport>(&prepared)) {
            done(
                {std::get<execution_contract::ExecutionFailure>(std::move(failure->value)), std::move(failure->message)}
            );
            return;
        }
        auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
        if (!task->Begin()) {
            throw std::logic_error("测试子任务转发权没有接纳");
        }
        BoundExecution bound{task->Metadata(), std::move(invocation.input), task->Deadline()};
        auto delivered = std::make_shared<std::atomic<bool>>(false);
        m_issued
            .push_back({std::move(bound), [task, delivered, done = std::move(done)](ExecutionOutcome outcome) mutable {
                            task->Complete(test::DeliveredTaskReport(outcome));
                            if (!delivered->exchange(true)) {
                                done(std::move(outcome));
                            }
                        }});
    }
    void StartRoot()
    {
        auto invocation = Invocation("workflow");
        const auto deadline = TaskTimePoint::clock::now() + 120s;
        const auto id = GenerateUuidV4();
        ASSERT_FALSE(m_tasks->AdmitRoot(id, PrepareRootAdmission(*m_nodes, invocation, deadline)));
        ExecuteRoot(id, std::move(invocation), [](ExecutionOutcome) {});
        ASSERT_EQ(m_issued.size(), 1U);
    }
    void RegisterExternal(const PluginAdvertisement& descriptor, std::uint64_t sequence = 1)
    {
        const std::string endpoint = "127.0.0.1:9502";
        const std::string node = "00000000-0000-4000-8000-000000000010";
        ASSERT_TRUE(m_nodes->RegisterNode(endpoint, node, 64).accepted);
        ASSERT_TRUE(m_nodes
                        ->ApplyReleaseReport(
                            {{endpoint, node},
                             {{GenerateUuidV4(), "127.0.0.1:9503", "跨插件测试", test::AdvertisePublication(descriptor)}
                             },
                             sequence}
                        )
                        .accepted);
    }
    std::string IssuedScope(std::size_t index) const
    {
        const auto& taskId = m_issued.at(index).invocation.assignment.binding.taskId;
        if (taskId.empty()) {
            throw std::logic_error("测试执行没有产生绑定scope");
        }
        return taskId;
    }
    dcp::TaskStreamChildRequest ChildMetadata()
    {
        const auto invocation = Invocation("compute");
        TaskStreamChildRequest child;
        child.operation = {invocation.selected.selection.release.pluginId, invocation.selected.selection.operation};
        child.request = {invocation.requestId, 4096, 4096, 0, TaskTimePoint::clock::now() + 120s};
        child.caller = {IssuedScope(0), m_pluginId, m_nodeId};
        child.controlInstanceId = m_issued[0].invocation.assignment.binding.controlInstanceId;
        return child;
    }
    bool LimitInstanceSessionCapacity(std::size_t maxSessions = 2)
    {
        auto advertisement = test::AdvertisePublication(m_descriptor);
        advertisement.maxLiveSessions = maxSessions;
        // 运行能力在进程实例内冻结，测试较小配置时登记一个新的实例。
        m_pluginId = GenerateUuidV4();
        return m_nodes
            ->ApplyReleaseReport(
                {{m_endpoint, m_nodeId}, {{m_pluginId, "127.0.0.1:9501", "任务测试", std::move(advertisement)}}, 2}
            )
            .accepted;
    }
    TaskReport DeliveredChild()
    {
        return {
            TaskDelivered{
                execution_contract::PayloadEncoding::kJson, 1, {m_descriptor.contract.release, "compute", m_pluginId}
            },
            "子结果已交付"
        };
    }
    struct Issued
    {
        BoundExecution invocation;
        execution_contract::ExecutionDone done;
    };
    std::string m_endpoint = "127.0.0.1:9500";
    std::string m_nodeId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    PluginAdvertisement m_descriptor;
    std::filesystem::path m_directory;
    std::unique_ptr<NodeService> m_nodes;
    std::unique_ptr<TaskCoordinator> m_tasks;
    std::vector<Issued> m_issued;
};

class PartialTaskCoordinatorTest final : public TaskCoordinatorTest
{
public:
    using Stage = SetupStage;
    void Prepare(Stage stage)
    {
        m_failSetupAfter = stage;
        SetUp();
    }
    void Cleanup() { TearDown(); }
    bool IsClean() const { return !m_nodes && !m_tasks && !std::filesystem::exists(m_directory); }

private:
    void TestBody() override {}
};
TEST(TaskCoordinatorTestSetupTest, EveryConstructedPrefixCanFailAndReleaseItsRealResources)
{
    using Stage = PartialTaskCoordinatorTest::Stage;
    for (const auto stage :
         {Stage::kDirectoryStarted, Stage::kNodeRegistered, Stage::kAdvertisement, Stage::kCoordinator}) {
        SCOPED_TRACE(static_cast<int>(stage));
        PartialTaskCoordinatorTest fixture;
        test::ScopeExit cleanup([&] { fixture.Cleanup(); });
        ::testing::TestPartResultArray failures;
        {
            ::testing::ScopedFakeTestPartResultReporter reporter(
                ::testing::ScopedFakeTestPartResultReporter::INTERCEPT_ONLY_CURRENT_THREAD, &failures
            );
            fixture.Prepare(stage);
        }
        ASSERT_EQ(failures.size(), 1);
        EXPECT_TRUE(failures.GetTestPartResult(0).fatally_failed());
        EXPECT_NE(std::string(failures.GetTestPartResult(0).message()).find("故意中断夹具装配"), std::string::npos);
        cleanup.Run();
        EXPECT_TRUE(fixture.IsClean());
    }
}

TEST_F(TaskCoordinatorTest, RootMetadataAdmissionRechecksInputLengthBeforeCreatingTree)
{
    const auto input = Invocation("compute");
    auto admission = PrepareRootAdmission(*m_nodes, input, TaskTimePoint::clock::now() + 2s);
    const auto id = GenerateUuidV4();
    // 不构造超大正文；任务边界必须使用调用方已拥有正文的准确长度。
    admission.inputSize = m_descriptor.publishedLimits.maxInputBytes + 1;
    const auto failure = m_tasks->AdmitRoot(id, admission);
    if (!failure.has_value()) {
        FAIL() << "输入超限必须返回拒绝结果";
    }
    EXPECT_EQ(failure->Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_EQ(m_tasks->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);

    admission.inputSize = input.inputData.size();
    ASSERT_FALSE(m_tasks->AdmitRoot(id, admission));
    EXPECT_EQ(m_tasks->Snapshot().rootTrees, 1U);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 0U);
    EXPECT_TRUE(m_issued.empty());
    m_tasks->FinishRoot(id);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
}

TEST_F(TaskCoordinatorTest, BusyRootKeepsInputAndCompletionUntilItCanReserveActualCapacity)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto child = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    ASSERT_TRUE(child->Begin());
    const auto childId = child->Metadata().binding.taskId;
    auto invocation = Invocation("compute_other");
    invocation.inputData = "waiting input";
    const auto id = GenerateUuidV4();
    ASSERT_FALSE(m_tasks->AdmitRoot(id, PrepareRootAdmission(*m_nodes, invocation, TaskTimePoint::clock::now() + 2s)));
    payload::Payload input(std::move(invocation.inputData));
    auto completions = std::make_shared<int>(0);
    int dispatches = 0;
    TaskDone done = [completions](TaskOutcome) { ++*completions; };
    const auto start = [&] {
        ++dispatches;
        return true;
    };
    ASSERT_FALSE(m_tasks->TryExecuteRoot(id, input, {{}, done, start}));
    EXPECT_EQ(test::PayloadBytes(input), "waiting input");
    EXPECT_EQ(*completions, 0);
    EXPECT_EQ(dispatches, 0);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 2U);
    child->Complete(DeliveredChild());
    ASSERT_FALSE(m_tasks->TryExecuteRoot(id, input, {{}, done, start}));
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({childId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    ASSERT_FALSE(m_tasks->TryExecuteRoot(id, input, {{}, done, start}));
    child.reset();
    EXPECT_TRUE(m_tasks->TryExecuteRoot(id, input, {{}, done, start}));
    EXPECT_EQ(dispatches, 1);
    EXPECT_EQ(*completions, 0);
    ASSERT_EQ(m_issued.size(), 2U);
    EXPECT_EQ(test::PayloadBytes(m_issued[1].invocation.input), "waiting input");
}

TEST_F(TaskCoordinatorTest, AdmissionCancellationAfterReservationPreventsBindingAndReturnsSlot)
{
    auto invocation = Invocation("compute_other");
    invocation.inputData = "unconsumed";
    const auto id = GenerateUuidV4();
    ASSERT_FALSE(m_tasks->AdmitRoot(id, PrepareRootAdmission(*m_nodes, invocation, TaskTimePoint::clock::now() + 2s)));
    payload::Payload input(std::move(invocation.inputData));
    auto completions = std::make_shared<int>(0);
    EXPECT_TRUE(m_tasks->TryExecuteRoot(
        id, input,
        {{},
         [completions](TaskOutcome outcome) {
             ++*completions;
             EXPECT_TRUE(outcome.WasNotStarted());
         },
         [] { return false; }}
    ));
    EXPECT_EQ(*completions, 1);
    EXPECT_EQ(test::PayloadBytes(input), "unconsumed");
    EXPECT_TRUE(m_issued.empty());
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 0U);
    EXPECT_TRUE(std::holds_alternative<NodeReservation>(
        m_nodes->ReserveNode({m_descriptor.contract.release, "compute_other"}, 0)
    ));
    m_tasks->FinishRoot(id);
}

TEST_F(TaskCoordinatorTest, CancelledPendingRootCannotDispatchWhenCapacityLaterReturns)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto child = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    auto invocation = Invocation("compute_other");
    const auto id = GenerateUuidV4();
    ASSERT_FALSE(m_tasks->AdmitRoot(id, PrepareRootAdmission(*m_nodes, invocation, TaskTimePoint::clock::now() + 2s)));
    payload::Payload input(std::string("cancelled"));
    auto completions = std::make_shared<int>(0);
    TaskDone done = [completions](TaskOutcome outcome) {
        ++*completions;
        EXPECT_TRUE(outcome.WasNotStarted());
    };
    ASSERT_FALSE(m_tasks->TryExecuteRoot(id, input, {{}, done, {}}));
    EXPECT_TRUE(m_tasks->CancelRoot(id, execution_contract::ExecutionCode::kCancelled));
    child.reset();
    EXPECT_TRUE(m_tasks->TryExecuteRoot(id, input, {{}, done, {}}));
    EXPECT_EQ(*completions, 1);
    EXPECT_EQ(m_issued.size(), 1U);
    EXPECT_EQ(test::PayloadBytes(input), "cancelled");
    m_tasks->FinishRoot(id);
}

TEST_F(TaskCoordinatorTest, WorkflowSessionHardLimitRejectsChildInsteadOfWaitingOnItsOwnParents)
{
    auto advertisement = test::AdvertisePublication(m_descriptor);
    m_pluginId = GenerateUuidV4();
    advertisement.maxLiveSessions = 2;
    advertisement.maxLiveSessions = 2;
    ASSERT_TRUE(
        m_nodes
            ->ApplyReleaseReport(
                {{m_endpoint, m_nodeId}, {{m_pluginId, "127.0.0.1:9501", "任务测试", std::move(advertisement)}}, 2}
            )
            .accepted
    );
    StartRoot();
    auto invocation = Invocation("workflow");
    const auto id = GenerateUuidV4();
    const auto deadline = TaskTimePoint::clock::now() + 2s;
    ASSERT_FALSE(m_tasks->AdmitRoot(id, PrepareRootAdmission(*m_nodes, invocation, deadline)));
    ExecuteRoot(id, std::move(invocation), [](ExecutionOutcome) {});
    const auto before = m_tasks->Snapshot();
    const auto rejected = m_tasks->PrepareChildTask(WithDeadline(ChildMetadata(), TaskTimePoint::clock::now() + 50ms));
    ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
    EXPECT_EQ(std::get<TaskReport>(rejected).Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, before.taskRecords);
}

TEST_F(TaskCoordinatorTest, PreparedChildOwnsCreditBeforeBodyAndAbandonmentClosesItsScope)
{
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    auto metadata = task->Metadata();
    EXPECT_EQ(task->Contract().request.inputSize, 4096U);
    EXPECT_EQ(metadata.binding.rootTaskId, m_issued[0].invocation.assignment.binding.rootTaskId);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 2U);
    EXPECT_FALSE(test::ConfirmBinding(*m_tasks, metadata));
    task.reset();
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
    auto abandoned = metadata;
    EXPECT_TRUE(test::ConfirmBinding(*m_tasks, abandoned));
    EXPECT_EQ(m_issued.size(), 1U);
}

TEST_F(TaskCoordinatorTest, CancellingPreparedChildPreventsBeginAndRetainsCreditUntilItsHandleEnds)
{
    StartRoot();
    auto child = ChildMetadata();
    const auto requestId = child.request.requestId;
    auto prepared = m_tasks->PrepareChildTask(std::move(child));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    auto metadata = task->Metadata();
    const auto before = m_tasks->Snapshot();
    ASSERT_TRUE(m_tasks->CancelChild(IssuedScope(0), requestId, m_nodeId, m_pluginId));
    EXPECT_FALSE(task->Begin());
    EXPECT_FALSE(task->Begin());
    EXPECT_TRUE(test::ConfirmBinding(*m_tasks, metadata));
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, before.activeCalls);
    EXPECT_EQ(m_issued.size(), 1U);

    // 未转发的确定事实允许退出；真实准备句柄结束前仍保有节点/Compute信用。
    auto cancelled = TaskReport::Failed(execution_contract::ExecutionCode::kCancelled, "准备后取消");
    cancelled.ConfirmNotStarted();
    task->Complete(cancelled);
    task->Complete(cancelled);
    task.reset();
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, before.activeCalls - 1);
    EXPECT_EQ(m_issued.size(), 1U);
}

TEST_F(TaskCoordinatorTest, CancellingRootBeforePreparedChildBeginsCannotForwardOrReleaseItsLiveHandle)
{
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto rootId = m_issued[0].invocation.assignment.binding.rootTaskId;
    ASSERT_TRUE(m_tasks->CancelRoot(rootId, execution_contract::ExecutionCode::kCancelled));
    EXPECT_FALSE(task->Begin());
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 2U);
    task.reset();
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
    EXPECT_EQ(m_issued.size(), 1U);
}

TEST_F(TaskCoordinatorTest, ChildUsesFixedInstanceLimitsDespiteSmallerParentFinalResultReservation)
{
    auto advertisement = test::AdvertisePublication(m_descriptor);
    for (auto& operation : advertisement.enabledOperations) {
        if (operation.operation.name == "compute") {
            operation.maxInputBytes = 128;
            operation.maxResultBytes = 1024;
        }
    }
    m_pluginId = GenerateUuidV4();
    ASSERT_TRUE(
        m_nodes
            ->ApplyReleaseReport(
                {{m_endpoint, m_nodeId}, {{m_pluginId, "127.0.0.1:9501", "固定容量测试", std::move(advertisement)}}, 2}
            )
            .accepted
    );
    auto invocation = Invocation("workflow");
    invocation.selected.maxResultSize = 16;  // 只预留父任务最终结果，与子操作固定容量无关。
    const auto id = GenerateUuidV4();
    const auto deadline = TaskTimePoint::clock::now() + 2s;
    ASSERT_FALSE(m_tasks->AdmitRoot(id, PrepareRootAdmission(*m_nodes, invocation, deadline)));
    ExecuteRoot(id, std::move(invocation), [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 1U);
    auto child = ChildMetadata();
    child.request.inputSize = 64;
    auto prepared = m_tasks->PrepareChildTask(std::move(child));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto contract = task->Contract();
    EXPECT_EQ(contract.request.inputSize, 64U);
    EXPECT_EQ(contract.request.maxInputSize, 128U);
    EXPECT_EQ(contract.request.maxResultSize, 1024U);
    EXPECT_EQ(task->Target().operation.maxResultBytes, 1024U);
    EXPECT_EQ(task->Target().operation.operation.name, "compute");
    ASSERT_TRUE(task->Begin());
    task->Complete(
        {TaskDelivered{PayloadEncoding::kJson, 512, {m_descriptor.contract.release, "compute", m_pluginId}},
         "子结果大于父最终结果预留，仍符合自己的固定操作容量"}
    );
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 2U);
}

TEST_F(TaskCoordinatorTest, MissingChildInputLengthCannotReserveOrCreateTask)
{
    StartRoot();
    const auto before = m_tasks->Snapshot();
    auto child = ChildMetadata();
    child.request.inputSize.reset();
    const auto prepared = m_tasks->PrepareChildTask(std::move(child));
    ASSERT_TRUE(std::holds_alternative<TaskReport>(prepared));
    EXPECT_EQ(std::get<TaskReport>(prepared).Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, before.taskRecords);
}

TEST_F(TaskCoordinatorTest, EveryRegisteredOperationCanBeRootAndCreateChildren)
{
    const auto rootId = GenerateUuidV4();
    auto invocation = Invocation("compute");
    const auto deadline = TaskTimePoint::clock::now() + 2s;
    ASSERT_FALSE(m_tasks->AdmitRoot(rootId, PrepareRootAdmission(*m_nodes, invocation, deadline)));
    ExecuteRoot(rootId, std::move(invocation), [](ExecutionOutcome) {});
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    const auto child = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    auto childBinding = child->Metadata();
    EXPECT_FALSE(test::ConfirmBinding(*m_tasks, childBinding));
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 2U);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 2U);
}

TEST_F(TaskCoordinatorTest, RegisteredCrossPluginOperationsNeedNoDependencyDeclaration)
{
    auto external = m_descriptor;
    external.contract.release.pluginId = "test.other";
    RegisterExternal(external);
    StartRoot();
    for (const auto* operation : {"compute", "compute_other"}) {
        auto child = ChildMetadata();
        child.operation = {external.contract.release.pluginId, operation};
        auto prepared = m_tasks->PrepareChildTask(child);
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
        const auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
        EXPECT_EQ(task->Metadata().selection.release, external.contract.release);
        EXPECT_EQ(task->Metadata().selection.operation, operation);
    }
    EXPECT_EQ(m_issued.size(), 1U);
}

TEST_F(TaskCoordinatorTest, CrossPluginOperationReusesRootSnapshotWithoutVersionFallback)
{
    auto external = m_descriptor;
    external.contract.release.pluginId = "test.other";
    RegisterExternal(external);
    StartRoot();
    auto child = ChildMetadata();
    child.operation = {external.contract.release.pluginId, "compute"};
    auto prepared = m_tasks->PrepareChildTask(child);
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    EXPECT_EQ(task->Metadata().selection.release, external.contract.release);
    task.reset();
    auto changed = external;
    changed.contract.release.version = "2.0.0";
    changed.contract.release.version += "+other";
    RegisterExternal(changed, 2);
    auto unavailable = m_tasks->PrepareChildTask(child);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(unavailable));
    EXPECT_EQ(std::get<TaskReport>(unavailable).Code(), execution_contract::ExecutionCode::kNotFound);
}

TEST_F(TaskCoordinatorTest, PreparedChildCanForwardOnlyOnceAndKeepsCreditUntilActualTail)
{
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    EXPECT_TRUE(task->Begin());
    EXPECT_FALSE(task->Begin());
    task->Complete(
        {execution_contract::ExecutionFailure{
             execution_contract::ExecutionCode::kUnavailable,
             {},
             std::nullopt,
             execution_contract::ExecutionFact::kNotStarted
         },
         "测试握手拒绝"}
    );
    EXPECT_FALSE(task->Begin());
    task.reset();
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
}

TEST_F(TaskCoordinatorTest, PreparedChildRejectsStaleControlBeforeReservingCredit)
{
    StartRoot();
    auto metadata = ChildMetadata();
    metadata.controlInstanceId = GenerateUuidV4();
    auto prepared = m_tasks->PrepareChildTask(std::move(metadata));
    ASSERT_TRUE(std::holds_alternative<TaskReport>(prepared));
    EXPECT_EQ(std::get<TaskReport>(prepared).Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
}

TEST_F(TaskCoordinatorTest, FullSessionsRejectNewChildUntilExecutionAndTransportBothExit)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(WithDeadline(ChildMetadata(), TaskTimePoint::clock::now() + 2s));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto first = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto taskId = first->Metadata().binding.taskId;
    ASSERT_TRUE(first->Begin());
    auto rejected = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
    EXPECT_EQ(std::get<TaskReport>(rejected).Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 2U);
    first->ObserveReturned();
    EXPECT_EQ(m_tasks->Snapshot().returnedExecutions, 1U);
    first->Complete(DeliveredChild());
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    rejected = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
    first.reset();
    auto admitted = m_tasks->PrepareChildTask(ChildMetadata());
    EXPECT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(admitted));
}

TEST_F(TaskCoordinatorTest, SessionExhaustionRejectsWithoutWaitingForTheRequestDeadline)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(WithDeadline(ChildMetadata(), TaskTimePoint::clock::now() + 2s));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto first = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto taskId = first->Metadata().binding.taskId;
    ASSERT_TRUE(first->Begin());
    first->Complete(DeliveredChild());
    const auto begin = TaskTimePoint::clock::now();
    auto rejected = m_tasks->PrepareChildTask(WithDeadline(ChildMetadata(), begin + 2s));
    ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
    EXPECT_EQ(std::get<TaskReport>(rejected).Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_LT(TaskTimePoint::clock::now() - begin, 200ms);
    EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 2U);
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
}

TEST_F(TaskCoordinatorTest, RejectedChildPreparationsReturnRecordCreditAndDoNotPreventDrain)
{
    TaskExecutionPort port =
        [this](NodeDispatchTarget, BoundExecution invocation, TaskPayloadReceiverFactory, TaskDone done) {
            m_issued.push_back({std::move(invocation), test::TaskResultAdapter(std::move(done))});
        };
    m_tasks =
        std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port), TaskCoordinatorOptions{1, 2});
    StartRoot();
    for (std::size_t attempt = 0; attempt < 3; ++attempt) {
        auto metadata = ChildMetadata();
        metadata.operation.operation = "missing";
        auto rejected = m_tasks->PrepareChildTask(std::move(metadata));
        ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
        EXPECT_EQ(std::get<TaskReport>(rejected).Code(), execution_contract::ExecutionCode::kNotFound);
        EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
        EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    }
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto child = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 2U);
    child.reset();
    const auto rootId = IssuedScope(0);
    m_tasks->FinishRoot(rootId);
    auto completed = std::move(m_issued[0].done);
    completed(ExecutionOutcome::Rejected(execution_contract::ExecutionCode::kCancelled, "测试执行前取消"));
    completed = {};
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, DepthRejectionKeepsCapacityCodeAndReturnsTheReservedSession)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity(10));
    StartRoot();
    std::string parentId = IssuedScope(0);
    std::vector<std::shared_ptr<TaskCoordinator::Task>> parents;
    for (std::size_t depth = 1; depth <= 8; ++depth) {
        auto metadata = ChildMetadata();
        metadata.caller.taskId = parentId;
        auto prepared = m_tasks->PrepareChildTask(std::move(metadata));
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
        parents.push_back(std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared)));
        parentId = parents.back()->Metadata().binding.taskId;
    }
    for (std::size_t attempt = 0; attempt < 3; ++attempt) {
        auto metadata = ChildMetadata();
        metadata.caller.taskId = parentId;
        const auto rejected = m_tasks->PrepareChildTask(std::move(metadata));
        ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
        EXPECT_EQ(std::get<TaskReport>(rejected).Code(), execution_contract::ExecutionCode::kUnavailable);
        EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
        EXPECT_EQ(m_tasks->Snapshot().taskRecords, 9U);
        EXPECT_EQ(m_tasks->Snapshot().activeCalls, 9U);
    }
    {
        // 根与八个父任务占九份会话；重复深度拒绝后仍能取得唯一空闲会话。
        auto available = m_nodes->ReserveNode({m_descriptor.contract.release, "compute"}, 0);
        ASSERT_TRUE(std::holds_alternative<NodeReservation>(available));
        EXPECT_TRUE(
            std::holds_alternative<ReserveFailure>(m_nodes->ReserveNode({m_descriptor.contract.release, "compute"}, 0))
        );
    }
    parents.clear();
    m_tasks->FinishRoot(IssuedScope(0));
    auto completed = std::move(m_issued[0].done);
    completed(ExecutionOutcome::Rejected(execution_contract::ExecutionCode::kCancelled, "测试执行前取消"));
    completed = {};
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 0U);
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, TreeCapacityRejectionDoesNotLeakRecordsOrReservedSessions)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    for (std::size_t index = 1; index < 1024; ++index) {
        auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
        ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
        // 尚未转发的句柄退出会归还会话，但历史节点仍计入根树总量。
    }
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1024U);
    for (std::size_t attempt = 0; attempt < 3; ++attempt) {
        const auto rejected = m_tasks->PrepareChildTask(ChildMetadata());
        ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
        EXPECT_EQ(std::get<TaskReport>(rejected).Code(), execution_contract::ExecutionCode::kUnavailable);
        EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
        EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1024U);
        EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
    }
    {
        auto available = m_nodes->ReserveNode({m_descriptor.contract.release, "compute"}, 0);
        EXPECT_TRUE(std::holds_alternative<NodeReservation>(available));
    }
    m_tasks->FinishRoot(IssuedScope(0));
    auto completed = std::move(m_issued[0].done);
    completed(ExecutionOutcome::Rejected(execution_contract::ExecutionCode::kCancelled, "测试执行前取消"));
    completed = {};
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, ConcurrentPreparationsKeepGlobalRecordCapacityAndUnavailableResults)
{
    TaskExecutionPort port =
        [this](NodeDispatchTarget, BoundExecution invocation, TaskPayloadReceiverFactory, TaskDone done) {
            m_issued.push_back({std::move(invocation), test::TaskResultAdapter(std::move(done))});
        };
    m_tasks =
        std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port), TaskCoordinatorOptions{1, 2});
    StartRoot();
    using ChildPreparation = std::variant<std::shared_ptr<TaskCoordinator::Task>, TaskReport>;
    std::promise<void> start;
    const auto ready = start.get_future().share();
    std::vector<std::future<ChildPreparation>> pending;
    test::ScopeExit release([&start] { start.set_value(); });
    for (std::size_t index = 0; index < 16; ++index) {
        pending.push_back(std::async(std::launch::async, [this, ready, metadata = ChildMetadata()]() mutable {
            ready.wait();
            return m_tasks->PrepareChildTask(std::move(metadata));
        }));
    }
    release.Run();
    std::vector<std::shared_ptr<TaskCoordinator::Task>> accepted;
    for (auto& future : pending) {
        auto prepared = future.get();
        if (auto* task = std::get_if<std::shared_ptr<TaskCoordinator::Task>>(&prepared)) {
            accepted.push_back(std::move(*task));
        } else {
            const auto& failure = std::get<TaskReport>(prepared);
            EXPECT_EQ(failure.Code(), execution_contract::ExecutionCode::kUnavailable);
            EXPECT_TRUE(failure.WasNotStarted());
        }
    }
    EXPECT_EQ(accepted.size(), 1U);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 2U);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 2U);
    accepted.clear();
    m_tasks->FinishRoot(IssuedScope(0));
    auto completed = std::move(m_issued[0].done);
    completed(ExecutionOutcome::Rejected(execution_contract::ExecutionCode::kCancelled, "测试执行前取消"));
    completed = {};
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, ParentNodeInvalidationRejectsBeforeCreatingAnotherChild)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto first = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto before = m_tasks->Snapshot();
    auto metadata = ChildMetadata();
    EXPECT_TRUE(m_nodes->InvalidateSession(first->Target()));
    auto rejected = m_tasks->PrepareChildTask(WithDeadline(metadata, TaskTimePoint::clock::now() + 2s));
    ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
    EXPECT_EQ(std::get<TaskReport>(rejected).Code(), execution_contract::ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, before.taskRecords);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, before.activeCalls);
    first.reset();
}

TEST_F(TaskCoordinatorTest, ParentCancellationRejectsChildBeforeItsDeadline)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(WithDeadline(ChildMetadata(), TaskTimePoint::clock::now() + 2s));
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto first = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto taskId = first->Metadata().binding.taskId;
    ASSERT_TRUE(first->Begin());
    first->Complete(DeliveredChild());
    auto metadata = ChildMetadata();
    EXPECT_TRUE(m_tasks->CancelRoot(
        m_issued[0].invocation.assignment.binding.rootTaskId, execution_contract::ExecutionCode::kCancelled
    ));
    auto rejected = m_tasks->PrepareChildTask(WithDeadline(metadata, TaskTimePoint::clock::now() + 2s));
    ASSERT_TRUE(std::holds_alternative<TaskReport>(rejected));
    // 任务尚未接纳，沿用父作用域关闭的准入错误；不能等到子任务期限才返回。
    EXPECT_EQ(std::get<TaskReport>(rejected).Code(), execution_contract::ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(std::get<TaskReport>(rejected).WasNotStarted());
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 2U);
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
}

TEST_F(TaskCoordinatorTest, CancelledRequestRejectsPreparationBeforeCreatingATask)
{
    StartRoot();
    auto metadata = ChildMetadata();
    const auto before = m_tasks->Snapshot();
    EXPECT_TRUE(m_tasks->CancelChild(IssuedScope(0), metadata.request.requestId, m_nodeId, m_pluginId));
    EXPECT_TRUE(m_tasks->CancelChild(IssuedScope(0), metadata.request.requestId, m_nodeId, m_pluginId));
    auto prepared = m_tasks->PrepareChildTask(std::move(metadata));
    ASSERT_TRUE(std::holds_alternative<TaskReport>(prepared));
    EXPECT_EQ(std::get<TaskReport>(prepared).Code(), execution_contract::ExecutionCode::kCancelled);
    EXPECT_TRUE(std::get<TaskReport>(prepared).WasNotStarted());
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, before.taskRecords);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, before.activeCalls);
}

TEST_F(TaskCoordinatorTest, PreparedChildUsesInitializedUuidGeneratorWhenSystemEntropyBecomesUnavailable)
{
    StartRoot();
    EXPECT_TRUE(IsValidUuid(GenerateUuidV4()));
    const auto before = m_tasks->Snapshot();
    const auto metadata = ChildMetadata();
    // seccomp 仅安装到临时原生线程，线程退出后自然消失；禁止换成复用线程的 bthread 或添加 TSYNC。
    auto preparing = std::async(std::launch::async, [this, metadata] {
        // 同时阻断随机系统调用与文件打开，不能通过临时打开 /dev/urandom 绕过本项运行期验证。
        std::vector<sock_filter> filter{
            BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_getrandom, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO),
#ifdef SYS_open
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_open, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO),
#endif
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO),
#ifdef SYS_openat2
            BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_openat2, 0, 1),
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EIO),
#endif
            BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        };
        sock_fprog program{static_cast<unsigned short>(filter.size()), filter.data()};
        if (::prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 ||
            ::prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program) != 0) {
            throw std::runtime_error("测试线程无法注入系统熵访问故障");
        }
        return m_tasks->PrepareChildTask(metadata);
    });
    auto prepared = preparing.get();
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto task = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    EXPECT_TRUE(IsValidUuid(task->Metadata().binding.taskId));
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, before.taskRecords + 1);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, before.activeCalls + 1);
    task.reset();
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, before.activeCalls);
    EXPECT_TRUE(IsValidUuid(GenerateUuidV4()));
    EXPECT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(m_tasks->PrepareChildTask(ChildMetadata()
    )));
}

TEST_F(TaskCoordinatorTest, RequestCancellationRejectsPreparationAndPreservesSiblingSession)
{
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    auto prepared = m_tasks->PrepareChildTask(ChildMetadata());
    ASSERT_TRUE(std::holds_alternative<std::shared_ptr<TaskCoordinator::Task>>(prepared));
    auto first = std::get<std::shared_ptr<TaskCoordinator::Task>>(std::move(prepared));
    const auto before = m_tasks->Snapshot();
    auto metadata = WithDeadline(ChildMetadata(), TaskTimePoint::clock::now() + 2s);
    EXPECT_TRUE(m_tasks->CancelChild(IssuedScope(0), metadata.request.requestId, m_nodeId, m_pluginId));
    EXPECT_TRUE(m_tasks->CancelChild(IssuedScope(0), metadata.request.requestId, m_nodeId, m_pluginId));
    auto cancelled = m_tasks->PrepareChildTask(metadata);
    ASSERT_TRUE(std::holds_alternative<TaskReport>(cancelled));
    EXPECT_EQ(std::get<TaskReport>(cancelled).Code(), execution_contract::ExecutionCode::kCancelled);
    EXPECT_TRUE(std::get<TaskReport>(cancelled).WasNotStarted());
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, before.taskRecords);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, before.activeCalls);
    // 首个请求没有收到同 requestId 取消，仍持有自己的派发权和计算信用。
    EXPECT_TRUE(first->Begin());
    const auto firstTaskId = first->Metadata().binding.taskId;
    first->Complete(DeliveredChild());
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({firstTaskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
}

TEST_F(TaskCoordinatorTest, ThrowingCancellationPortDoesNotSkipOtherRootDestinationsOrReleaseCredit)
{
    auto attempted = std::make_shared<std::vector<std::string>>();
    m_tasks->ConfigureLifecycle([attempted](const NodeDispatchTarget&, const std::string& taskId, auto) {
        attempted->push_back(taskId);
        if (attempted->size() == 1) {
            throw std::runtime_error("测试取消通道初始化失败");
        }
        return false;
    });
    StartRoot();
    const auto rootId = IssuedScope(0);
    auto completed = std::make_shared<std::size_t>(0);
    for (int index = 0; index < 2; ++index) {
        auto child = Child(Invocation("compute"));
        child.metadata.caller.taskId = rootId;
        InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [completed](ExecutionOutcome) {
            ++*completed;
        });
    }
    ASSERT_EQ(m_issued.size(), 3U);
    EXPECT_NO_THROW(EXPECT_TRUE(m_tasks->CancelRoot(rootId, execution_contract::ExecutionCode::kCancelled)));
    EXPECT_EQ(attempted->size(), 3U);
    EXPECT_EQ(m_tasks->Snapshot().awaitingExecutionExit, 3U);
    for (auto& issued : m_issued) {
        auto done = std::move(issued.done);
        done(ExecutionOutcome::Failed(execution_contract::ExecutionCode::kCancelled, "测试执行实际返回"));
        const auto& taskId = issued.invocation.assignment.binding.taskId;
        EXPECT_TRUE(
            m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
        );
    }
    EXPECT_EQ(*completed, 2U);
    EXPECT_TRUE(m_tasks->WaitDrained(1s));
    m_tasks->ConfigureLifecycle({});
}

TEST_F(TaskCoordinatorTest, CancellingChildClosesDescendantsButPreservesRootAndSibling)
{
    auto cancelled = std::make_shared<std::vector<std::string>>();
    m_tasks->ConfigureLifecycle([this, cancelled](
                                    const NodeDispatchTarget& target, const std::string& taskId,
                                    execution_contract::ExecutionCode reason
                                ) {
        cancelled->push_back(taskId);
        const auto issued = std::find_if(m_issued.begin(), m_issued.end(), [&](const auto& call) {
            return call.invocation.assignment.binding.taskId == taskId &&
                   call.invocation.assignment.binding.nodeInstanceId == target.nodeInstanceId;
        });
        if (issued == m_issued.end() || !issued->done) {
            return false;
        }
        auto completed = issued->done;
        completed(ExecutionOutcome::Failed(reason, "测试执行端接收准确取消", {}, std::nullopt, true));
        return true;
    });
    StartRoot();
    const auto root = IssuedScope(0);
    std::vector<execution_contract::ExecutionCode> outcomes;
    auto parent = Child(Invocation("workflow"));
    const auto requestId = parent.metadata.request.requestId;
    parent.metadata.caller.taskId = root;
    InvokeChild(std::move(parent), TaskTimePoint::clock::now() + 120s, [&](ExecutionOutcome result) {
        outcomes.push_back(result.Code());
    });
    ASSERT_EQ(m_issued.size(), 2U);
    const auto parentTaskId = IssuedScope(1);
    auto leaf = Child(Invocation("compute"));
    leaf.metadata.caller.taskId = parentTaskId;
    InvokeChild(std::move(leaf), TaskTimePoint::clock::now() + 120s, [&](ExecutionOutcome result) {
        outcomes.push_back(result.Code());
    });
    ASSERT_EQ(m_issued.size(), 3U);
    const auto leafScope = IssuedScope(2);
    auto sibling = Child(Invocation("workflow"));
    sibling.metadata.caller.taskId = root;
    InvokeChild(std::move(sibling), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 4U);
    EXPECT_TRUE(m_tasks->CancelChild(root, requestId));
    EXPECT_EQ(cancelled->size(), 2U);
    EXPECT_EQ(
        outcomes, (std::vector<execution_contract::ExecutionCode>(2, execution_contract::ExecutionCode::kCancelled))
    );
    auto rootMetadata = test::Assignment(m_issued[0].invocation);
    auto siblingMetadata = test::Assignment(m_issued[3].invocation);
    auto parentMetadata = test::Assignment(m_issued[1].invocation);
    auto leafMetadata = test::Assignment(m_issued[2].invocation);
    EXPECT_FALSE(test::ConfirmBinding(*m_tasks, rootMetadata));
    EXPECT_FALSE(test::ConfirmBinding(*m_tasks, siblingMetadata));
    EXPECT_TRUE(test::ConfirmBinding(*m_tasks, parentMetadata));
    EXPECT_TRUE(test::ConfirmBinding(*m_tasks, leafMetadata));
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({leafScope, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    m_issued[2].done = {};
}

TEST_F(TaskCoordinatorTest, OnlyExactRootScopeCanUpdateLatestProgressAndLateVersionsAreIgnored)
{
    StartRoot();
    const auto taskId = IssuedScope(0);
    execution_contract::ExecutionState state{
        taskId,
        execution_contract::ExecutionPhase::kAccepted,
        {},
        {},
        execution_contract::ExecutionProgress{"Calculating", 2, 3, 2}
    };
    EXPECT_TRUE(m_tasks->ReportExecutionState(state));
    auto progress = m_tasks->RootProgress(m_issued[0].invocation.assignment.binding.rootTaskId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->completed, 2U);
    state.progress = execution_contract::ExecutionProgress{"Preparing", 0, 3, 1};
    EXPECT_TRUE(m_tasks->ReportExecutionState(state));
    progress = m_tasks->RootProgress(m_issued[0].invocation.assignment.binding.rootTaskId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->stage, "Calculating");
    auto old = state;
    old.taskId = GenerateUuidV4();
    old.progress = execution_contract::ExecutionProgress{"other", 0, 0, 9};
    EXPECT_FALSE(m_tasks->ReportExecutionState(old));
    auto child = Child(Invocation("compute"));
    child.metadata.caller.taskId = taskId;
    InvokeChild(std::move(child), TaskTimePoint::clock::now() + 1s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    state.taskId = IssuedScope(1);
    state.progress = execution_contract::ExecutionProgress{"leaf", 1, 1, 10};
    EXPECT_TRUE(m_tasks->ReportExecutionState(state));
    progress = m_tasks->RootProgress(m_issued[0].invocation.assignment.binding.rootTaskId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->stage, "Calculating");
}
TEST_F(TaskCoordinatorTest, RejectionCallbackThrowingIsStillDeliveredOnce)
{
    int calls = 0;
    EXPECT_NO_THROW(ExecuteRoot(GenerateUuidV4(), Invocation("workflow"), [&calls](ExecutionOutcome) {
        ++calls;
        throw std::runtime_error("回调异常");
    }));
    EXPECT_EQ(calls, 1);
}

TEST_F(TaskCoordinatorTest, ChildCannotExtendShorterParentDeadline)
{
    StartRoot();
    auto parent = Child(Invocation("workflow"));
    parent.metadata.request.deadline = TaskTimePoint::clock::now() + 1s;
    parent.metadata.caller.taskId = m_issued[0].invocation.assignment.binding.taskId;
    const auto parentDeadline = TaskTimePoint::clock::now() + 1s;
    InvokeChild(std::move(parent), parentDeadline, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    auto child = Child(Invocation("compute"));
    child.metadata.request.deadline = TaskTimePoint::clock::now() + 120s;
    child.metadata.caller.taskId = m_issued[1].invocation.assignment.binding.taskId;
    InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 3U);
    EXPECT_LE(m_issued[2].invocation.deadline, parentDeadline);
    auto metadata = test::Assignment(m_issued[2].invocation);
    auto deadline = TaskTimePoint::clock::now() + 120s;
    EXPECT_FALSE(m_tasks->ConfirmTaskBinding(metadata, deadline));
    EXPECT_LE(deadline, TaskTimePoint::clock::now() + 1s);
    const auto originalOutput = metadata.selectedOutputEncoding;
    ASSERT_NE(originalOutput, PayloadEncoding::kUnspecified);
    metadata.selectedOutputEncoding = PayloadEncoding::kBinary;
    if (originalOutput == PayloadEncoding::kBinary) {
        metadata.selectedOutputEncoding = PayloadEncoding::kJson;
    }
    const auto mismatch = m_tasks->ConfirmTaskBinding(metadata, deadline);
    ASSERT_TRUE(mismatch);
    EXPECT_EQ(mismatch->Code(), execution_contract::ExecutionCode::kInstanceMismatch);
}
TEST_F(TaskCoordinatorTest, ExpiredShortParentCannotCreateMoreChildren)
{
    StartRoot();
    auto parent = Child(Invocation("workflow"));
    parent.metadata.caller.taskId = m_issued[0].invocation.assignment.binding.taskId;
    InvokeChild(std::move(parent), TaskTimePoint::clock::now() + 20ms, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    std::this_thread::sleep_for(30ms);
    auto child = Child(Invocation("compute"));
    child.metadata.caller.taskId = m_issued[1].invocation.assignment.binding.taskId;
    std::optional<ExecutionOutcome> rejected;
    InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [&rejected](ExecutionOutcome result) {
        rejected = std::move(result);
    });
    if (!rejected) {
        FAIL() << "必须返回拒绝结果";
        return;
    }
    EXPECT_EQ(rejected->Code(), execution_contract::ExecutionCode::kTimeout);
    EXPECT_EQ(m_issued.size(), 2U);
}

TEST_F(TaskCoordinatorTest, RootCompletionRetainsRecordsUntilExecutionAndCallbackExit)
{
    StartRoot();
    const auto taskId = IssuedScope(0);
    m_tasks->FinishRoot(m_issued[0].invocation.assignment.binding.rootTaskId);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    m_issued[0].done(test::Succeeded("完成"));
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    auto oldScope = taskId;
    oldScope = GenerateUuidV4();
    EXPECT_FALSE(
        m_tasks->ReportExecutionState({oldScope, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    m_issued[0].done = {};
    EXPECT_EQ(m_tasks->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, MaximumDrainDeadlineWaitsForActualExitAndReleasesOnNotification)
{
    StartRoot();
    const auto taskId = IssuedScope(0);
    m_tasks->FinishRoot(m_issued[0].invocation.assignment.binding.rootTaskId);
    m_issued[0].done(test::Succeeded("完成"));
    auto drained = std::async(std::launch::async, [this] { return m_tasks->WaitDrainedUntil(TaskTimePoint::max()); });
    EXPECT_EQ(drained.wait_for(10ms), std::future_status::timeout);
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    EXPECT_EQ(drained.wait_for(10ms), std::future_status::timeout);
    m_issued[0].done = {};
    EXPECT_EQ(drained.wait_for(1s), std::future_status::ready);
    EXPECT_TRUE(drained.get());
}

TEST_F(TaskCoordinatorTest, RootAndChildKeepOwnBindingAndRetainCapacityUntilBothExitFacts)
{
    ASSERT_TRUE(m_nodes->RegisterNode(m_endpoint, m_nodeId, 3).accepted);
    StartRoot();
    const auto workflowScope = IssuedScope(0);
    auto child = Child(Invocation("compute"));
    child.metadata.caller.taskId = workflowScope;
    child.input = payload::Payload(std::string("子"));
    int childCompletions = 0;
    const auto deadline = TaskTimePoint::clock::now() + 120s;
    InvokeChild(std::move(child), deadline, [&](ExecutionOutcome) { ++childCompletions; });

    auto root = Invocation("compute_other");
    root.inputData = "root";
    root.selected.maxResultSize = 64;
    const auto rootId = GenerateUuidV4();
    ASSERT_FALSE(m_tasks->AdmitRoot(rootId, PrepareRootAdmission(*m_nodes, root, deadline)));
    int rootCompletions = 0;
    ExecuteRoot(rootId, std::move(root), [&](ExecutionOutcome) { ++rootCompletions; });
    ASSERT_EQ(m_issued.size(), 3U);

    const auto childScope = IssuedScope(1);
    const auto rootScope = IssuedScope(2);
    EXPECT_EQ(
        m_issued[1].invocation.assignment.binding.rootTaskId, m_issued[0].invocation.assignment.binding.rootTaskId
    );
    EXPECT_EQ(m_issued[2].invocation.assignment.binding.rootTaskId, rootId);
    EXPECT_EQ(rootScope, rootId);
    EXPECT_NE(rootScope, childScope);
    for (const auto index : {1U, 2U}) {
        EXPECT_EQ(m_issued[index].invocation.assignment.binding.nodeInstanceId, m_nodeId);
        EXPECT_EQ(m_issued[index].invocation.assignment.binding.pluginInstanceId, m_pluginId);
        auto metadata = test::Assignment(m_issued[index].invocation);
        EXPECT_FALSE(test::ConfirmBinding(*m_tasks, metadata));
        metadata.requestId += "-changed";
        EXPECT_TRUE(test::ConfirmBinding(*m_tasks, metadata));
    }
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 3U);
    const auto selection = dcp::PluginSelection{
        m_issued[2].invocation.assignment.selection.release, m_issued[2].invocation.assignment.selection.operation
    };
    const auto hasNodeCapacity = [&] {
        return std::holds_alternative<NodeReservation>(m_nodes->ReserveNode(selection, 0));
    };
    EXPECT_FALSE(hasNodeCapacity());

    // 根执行先退出；逻辑完成后仍保留调用闭包，不能提前归还节点预留或 Compute 信用。
    m_tasks->FinishRoot(rootId);
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({rootScope, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({rootScope, execution_contract::ExecutionPhase::kAccepted, {}, {}, {}}, m_nodeId)
    );
    m_issued[2].done(test::Succeeded("完成"));
    EXPECT_EQ(rootCompletions, 1);
    EXPECT_FALSE(hasNodeCapacity());
    m_issued[2].done = {};
    EXPECT_EQ(m_tasks->Snapshot().rootTrees, 1U);
    EXPECT_TRUE(hasNodeCapacity());
    auto freeSlot = m_nodes->ReserveNode(selection, 0);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(freeSlot));

    // 子调用先清理传输尾部；准确执行退出到来后才归还剩余 Compute 信用。
    m_issued[1].done(test::Succeeded("完成"));
    m_issued[1].done = {};
    EXPECT_EQ(childCompletions, 1);
    EXPECT_FALSE(hasNodeCapacity());
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({childScope, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
    EXPECT_TRUE(hasNodeCapacity());
}

TEST_F(TaskCoordinatorTest, UnknownExecutionKeepsGlobalRecordAdmissionClosed)
{
    TaskExecutionPort port;
    port = [this](NodeDispatchTarget, BoundExecution invocation, TaskPayloadReceiverFactory, TaskDone done) {
        m_issued.push_back({std::move(invocation), test::TaskResultAdapter(std::move(done))});
    };
    m_tasks =
        std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port), TaskCoordinatorOptions{1, 1});
    StartRoot();
    const auto taskId = IssuedScope(0);
    m_tasks->FinishRoot(m_issued[0].invocation.assignment.binding.rootTaskId);
    auto completion = std::move(m_issued[0].done);
    completion(
        ExecutionOutcome::Failed(execution_contract::ExecutionCode::kTimeout, "执行尚未退出", {}, std::nullopt, true)
    );
    completion = {};
    EXPECT_FALSE(m_tasks->WaitDrained(1ms));
    auto next = Invocation("workflow");
    auto rejected =
        m_tasks->AdmitRoot(GenerateUuidV4(), PrepareRootAdmission(*m_nodes, next, TaskTimePoint::clock::now() + 120s));
    if (!rejected) {
        FAIL() << "必须返回拒绝结果";
        return;
    }
    EXPECT_EQ(rejected->Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    EXPECT_FALSE(
        m_tasks->AdmitRoot(GenerateUuidV4(), PrepareRootAdmission(*m_nodes, next, TaskTimePoint::clock::now() + 120s))
    );
}

TEST_F(TaskCoordinatorTest, LateNotStartedProofAfterCancellationReturnsCredit)
{
    StartRoot();
    auto child = Child(Invocation("compute"));
    child.metadata.caller.taskId = m_issued[0].invocation.assignment.binding.taskId;
    InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    const auto taskId = IssuedScope(1);
    ASSERT_TRUE(m_tasks->CancelRoot(
        m_issued[0].invocation.assignment.binding.rootTaskId, execution_contract::ExecutionCode::kCancelled
    ));
    auto rejected = ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInvalidArgument, "未发送执行");
    rejected.ConfirmNotStarted();
    auto late = std::move(m_issued[1].done);
    late(std::move(rejected));
    late = {};
}

TEST_F(TaskCoordinatorTest, AccurateExitKeepsExactRetiredConfirmation)
{
    StartRoot();
    const auto taskId = IssuedScope(0);
    const auto rootId = m_issued[0].invocation.assignment.binding.rootTaskId;
    m_tasks->FinishRoot(rootId);
    auto completed = std::move(m_issued[0].done);
    completed(test::Succeeded("业务结果已完成"));
    completed = {};
    ASSERT_TRUE(
        m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    ASSERT_EQ(m_tasks->Snapshot().rootTrees, 0U);
    ASSERT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    ASSERT_TRUE(m_tasks->WaitDrained(0ms));

    execution_contract::ExecutionState exited{
        taskId, execution_contract::ExecutionPhase::kDrained, execution_contract::ExecutionCode::kSucceeded, {}, {}
    };
    EXPECT_TRUE(m_tasks->ReportExecutionState(exited, m_nodeId));
    EXPECT_TRUE(m_tasks->ReportExecutionState(exited, m_nodeId));
    EXPECT_TRUE(m_tasks->ReportExecutionState(exited, m_pluginId));
    m_tasks->FinishRoot(rootId);
    m_tasks->FinishRoot(rootId);
    EXPECT_FALSE(m_tasks->CancelRoot(rootId, execution_contract::ExecutionCode::kCancelled));
    EXPECT_FALSE(m_tasks->ReportExecutionState(exited));
    EXPECT_FALSE(m_tasks->ReportExecutionState(exited, GenerateUuidV4()));
    exited.phase = execution_contract::ExecutionPhase::kReturned;
    EXPECT_FALSE(m_tasks->ReportExecutionState(exited, m_nodeId));
    exited.phase = execution_contract::ExecutionPhase::kDrained;
    exited.taskId = GenerateUuidV4();
    EXPECT_FALSE(m_tasks->ReportExecutionState(exited, m_nodeId));
    EXPECT_EQ(m_tasks->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    EXPECT_FALSE(m_tasks->RootProgress(taskId));
}

TEST_F(TaskCoordinatorTest, LateNotStartedProofRetiresTreeBeforeFormalSourceReport)
{
    StartRoot();
    const auto taskId = IssuedScope(0);
    ASSERT_TRUE(m_tasks->CancelRoot(taskId, execution_contract::ExecutionCode::kCancelled));
    auto completed = std::move(m_issued[0].done);
    auto neverStarted = ExecutionOutcome::Rejected(execution_contract::ExecutionCode::kCancelled, "执行授权前结束");
    completed(std::move(neverStarted));
    completed = {};
    ASSERT_EQ(m_tasks->Snapshot().rootTrees, 0U);
    execution_contract::ExecutionState exited{
        taskId,
        execution_contract::ExecutionPhase::kDrained,
        execution_contract::ExecutionCode::kCancelled,
        execution_contract::ExecutionCode::kCancelled,
        {}
    };
    EXPECT_TRUE(m_tasks->ReportExecutionState(exited, m_nodeId));
    EXPECT_TRUE(m_tasks->ReportExecutionState(exited, m_nodeId));
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, RetiredSourceCannotChangeReplacementNodeOrAuthorizeOldScope)
{
    StartRoot();
    const auto oldScope = IssuedScope(0);
    const auto oldNode = m_nodeId;
    m_tasks->FinishRoot(oldScope);
    auto completed = std::move(m_issued[0].done);
    completed(ExecutionOutcome::Rejected(execution_contract::ExecutionCode::kCancelled, "未开始计算"));
    completed = {};
    ASSERT_EQ(m_tasks->Snapshot().rootTrees, 0U);
    m_issued.clear();

    m_nodeId = GenerateUuidV4();
    m_pluginId = GenerateUuidV4();
    ASSERT_TRUE(m_nodes->RegisterNode(m_endpoint, m_nodeId, 64).accepted);
    ASSERT_TRUE(m_nodes
                    ->ApplyReleaseReport(
                        {{m_endpoint, m_nodeId},
                         {{m_pluginId, "127.0.0.1:9501", "新实例", test::AdvertisePublication(m_descriptor)}},
                         1}
                    )
                    .accepted);
    StartRoot();
    const auto newScope = IssuedScope(0);
    const auto before = m_tasks->Snapshot();
    execution_contract::ExecutionState oldExit{oldScope, execution_contract::ExecutionPhase::kDrained, {}, {}, {}};
    EXPECT_TRUE(m_tasks->ReportExecutionState(oldExit, oldNode));
    EXPECT_FALSE(m_tasks->ReportExecutionState(oldExit, m_nodeId));
    execution_contract::ExecutionState newExit{newScope, execution_contract::ExecutionPhase::kDrained, {}, {}, {}};
    EXPECT_FALSE(m_tasks->ReportExecutionState(newExit, oldNode));
    const auto after = m_tasks->Snapshot();
    EXPECT_EQ(after.rootTrees, before.rootTrees);
    EXPECT_EQ(after.activeCalls, before.activeCalls);
    EXPECT_EQ(after.awaitingExecutionExit, before.awaitingExecutionExit);

    execution_contract::ExecutionAssignment metadata;
    metadata.binding = m_issued[0].invocation.assignment.binding;
    metadata.binding.taskId = oldScope;
    EXPECT_TRUE(test::ConfirmBinding(*m_tasks, metadata));
    auto child = ChildMetadata();
    child.caller.taskId = oldScope;
    const auto prepared = m_tasks->PrepareChildTask(WithDeadline(std::move(child), TaskTimePoint::clock::now() + 1s));
    EXPECT_TRUE(std::holds_alternative<TaskReport>(prepared));
    EXPECT_FALSE(m_tasks->CancelChild(oldScope, GenerateUuidV4()));
    ASSERT_TRUE(
        m_tasks->ReportExecutionState({newScope, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
}

TEST_F(TaskCoordinatorTest, RetiredConfirmationWindowIsBoundedAndDoesNotHoldLiveCredit)
{
    TaskExecutionPort port =
        [this](NodeDispatchTarget, BoundExecution invocation, TaskPayloadReceiverFactory, TaskDone done) {
            m_issued.push_back({std::move(invocation), test::TaskResultAdapter(std::move(done))});
        };
    TaskCoordinatorOptions options;
    options.maxTaskRecords = 2;
    options.maxRootTrees = 1;
    m_tasks = std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port), options);
    std::vector<std::string> scopes;
    for (std::size_t index = 0; index < 3; ++index) {
        auto invocation = Invocation("compute_other");
        const auto deadline = TaskTimePoint::clock::now() + 1s;
        const auto taskId = GenerateUuidV4();
        ASSERT_FALSE(m_tasks->AdmitRoot(taskId, PrepareRootAdmission(*m_nodes, invocation, deadline)));
        ExecuteRoot(taskId, std::move(invocation), [](ExecutionOutcome) {});
        ASSERT_EQ(m_issued.size(), index + 1);
        m_tasks->FinishRoot(taskId);
        auto completed = std::move(m_issued.back().done);
        completed(ExecutionOutcome::Rejected(execution_contract::ExecutionCode::kCancelled, "执行前取消"));
        completed = {};
        scopes.push_back(taskId);
        EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    }
    const auto report = [this](const std::string& taskId) {
        return m_tasks->ReportExecutionState(
            {taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId
        );
    };
    EXPECT_FALSE(report(scopes[0]));
    EXPECT_TRUE(report(scopes[1]));
    EXPECT_TRUE(report(scopes[2]));
    auto reused = Invocation("compute_other");
    EXPECT_TRUE(m_tasks->AdmitRoot(scopes[2], PrepareRootAdmission(*m_nodes, reused, TaskTimePoint::clock::now() + 1s))
    );
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, OwnedRootCompletionNeverCopiesItsCaptureAndRetainsItUntilTheActualTail)
{
    struct Completion
    {
        std::shared_ptr<bool> rejectCopy;
        int& notifications;
        bool standardException;
        std::shared_ptr<int> tail;
        Completion(std::shared_ptr<bool> reject, int& count, bool standard, std::shared_ptr<int> capture)
            : rejectCopy(std::move(reject))
            , notifications(count)
            , standardException(standard)
            , tail(std::move(capture))
        {
        }
        Completion(const Completion& source)
            : rejectCopy(source.rejectCopy)
            , notifications(source.notifications)
            , standardException(source.standardException)
            , tail(source.tail)
        {
            if (*rejectCopy) {
                if (standardException) {
                    throw std::runtime_error("测试完成捕获准备失败");
                }
                throw 1;
            }
        }
        void operator()(ExecutionOutcome outcome) const
        {
            ++notifications;
            EXPECT_EQ(outcome.Code(), execution_contract::ExecutionCode::kSucceeded);
            EXPECT_FALSE(outcome.ExecutionMayContinue());
            EXPECT_EQ(*tail, 7);
        }
    };
    for (const bool standardException : {false, true}) {
        SCOPED_TRACE(standardException);
        auto invocation = Invocation("compute_other");
        const auto deadline = TaskTimePoint::clock::now() + 1s;
        const auto id = GenerateUuidV4();
        ASSERT_FALSE(m_tasks->AdmitRoot(id, PrepareRootAdmission(*m_nodes, invocation, deadline)));
        auto rejectCopy = std::make_shared<bool>(false);
        auto tail = std::make_shared<int>(7);
        std::weak_ptr<int> released = tail;
        int notifications = 0;
        execution_contract::ExecutionDone done = Completion(rejectCopy, notifications, standardException, tail);
        tail.reset();
        *rejectCopy = true;
        EXPECT_NO_THROW(ExecuteRoot(id, std::move(invocation), std::move(done)));
        done = {};
        ASSERT_EQ(m_issued.size(), 1U);
        EXPECT_EQ(notifications, 0);
        m_issued.front().done(test::Succeeded("完成"));
        EXPECT_EQ(notifications, 1);
        EXPECT_FALSE(released.expired());
        m_tasks->FinishRoot(id);
        EXPECT_TRUE(m_tasks->ReportExecutionState(
            {id, execution_contract::ExecutionPhase::kDrained, execution_contract::ExecutionCode::kSucceeded, {}, {}},
            m_nodeId
        ));
        EXPECT_FALSE(m_tasks->WaitDrained(0ms));
        m_issued.clear();
        EXPECT_TRUE(released.expired());
        EXPECT_TRUE(m_tasks->WaitDrained(0ms));
    }
}

TEST_F(TaskCoordinatorTest, DispatchBoundaryExceptionKeepsUnknownExecutionUntilAccurateExit)
{
    for (const bool standardException : {false, true}) {
        SCOPED_TRACE(standardException);
        TaskExecutionPort port;
        port = [standardException](NodeDispatchTarget, BoundExecution, TaskPayloadReceiverFactory, TaskDone) {
            if (standardException) {
                throw std::runtime_error("交付边界异常，无法证明执行是否开始");
            }
            throw 1;
        };
        m_tasks = std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port));
        auto invocation = Invocation("compute_other");
        const auto deadline = TaskTimePoint::clock::now() + 1s;
        const auto id = GenerateUuidV4();
        ASSERT_FALSE(m_tasks->AdmitRoot(id, PrepareRootAdmission(*m_nodes, invocation, deadline)));
        bool delivered = false;
        ExecuteRoot(id, std::move(invocation), [&](ExecutionOutcome outcome) {
            delivered = true;
            EXPECT_TRUE(outcome.ExecutionMayContinue());
            EXPECT_FALSE(outcome.WasNotStarted());
            m_tasks->FinishRoot(id);
        });
        EXPECT_TRUE(delivered);
        EXPECT_FALSE(m_tasks->WaitDrained(0ms));
        EXPECT_TRUE(
            m_tasks->ReportExecutionState({id, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
        );
        EXPECT_TRUE(m_tasks->WaitDrained(0ms));
    }
}

TEST_F(TaskCoordinatorTest, SessionReservationRemainsUntilAccurateActualExit)
{
    TaskExecutionPort port;
    port = [this](NodeDispatchTarget, BoundExecution invocation, TaskPayloadReceiverFactory, TaskDone done) {
        m_issued.push_back({std::move(invocation), test::TaskResultAdapter(std::move(done))});
    };
    m_tasks =
        std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port), TaskCoordinatorOptions{2, 8});
    ASSERT_TRUE(LimitInstanceSessionCapacity());
    StartRoot();
    auto child = Child(Invocation("compute"));
    child.metadata.caller.taskId = m_issued[0].invocation.assignment.binding.taskId;
    InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    const auto taskId = IssuedScope(1);
    auto completed = std::move(m_issued[1].done);
    completed(
        ExecutionOutcome::Failed(execution_contract::ExecutionCode::kTimeout, "执行尚未退出", {}, std::nullopt, true)
    );
    completed = {};
    std::optional<ExecutionOutcome> rejected;
    auto second = Child(Invocation("compute"));
    second.metadata.caller.taskId = m_issued[0].invocation.assignment.binding.taskId;
    InvokeChild(std::move(second), TaskTimePoint::clock::now() + 30ms, [&rejected](ExecutionOutcome value) {
        rejected = std::move(value);
    });
    if (!rejected) {
        FAIL() << "必须返回拒绝结果";
        return;
    }
    EXPECT_EQ(rejected->Code(), execution_contract::ExecutionCode::kUnavailable);
    auto stale = taskId;
    stale = GenerateUuidV4();
    EXPECT_FALSE(
        m_tasks->ReportExecutionState({stale, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
    EXPECT_TRUE(
        m_tasks->ReportExecutionState({taskId, execution_contract::ExecutionPhase::kDrained, {}, {}, {}}, m_nodeId)
    );
}

}  // namespace
}  // namespace dcp

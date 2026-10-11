#include <chrono>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <unistd.h>

#include "contracts/PluginContract.h"
#include "data/DataOptions.h"
#include "data/ProducerDataStore.h"
#include "infra/identity/Uuid.h"
#include "job/TaskCoordinator.h"
#include "node/NodeService.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginAdvertisementTestSupport.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::BoundExecution;
using execution_contract::ExecutionOutcome;

class TaskCoordinatorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-task-coordinator-" + GenerateUuidV4());
        m_nodes = std::make_unique<NodeService>(NodeServiceOptions{});
        ASSERT_TRUE(m_nodes->Start());
        m_descriptor.release.pluginId = "test.task";
        m_descriptor.displayName = "任务授权测试";
        m_descriptor.release.version = "1.0.0";
        m_descriptor.release.packageDigest.assign(64, 'a');
        const PayloadSchema schema{"test.payload", 1, execution_contract::PayloadEncoding::kJson};
        m_descriptor.operations = {
            {"workflow", schema, schema, PluginOperationKind::kWorkflow},
            {"compute", schema, schema, PluginOperationKind::kCompute, PluginOperationVisibility::kInternal},
            {"compute_public", schema, schema, PluginOperationKind::kCompute}
        };
        ASSERT_TRUE(m_nodes->RegisterNode(m_endpoint, m_nodeId, 64).accepted);
        ASSERT_TRUE(m_nodes
                        ->ApplyReleaseReport(
                            {{m_endpoint, m_nodeId},
                             {{m_pluginId, "127.0.0.1:9501", "任务测试", dcp::test::AdvertisePublication(m_descriptor)}
                             },
                             1}
                        )
                        .accepted);
        TaskExecutionPort port;
        port.execute = [this](
                           NodeDispatchTarget, BoundExecution invocation, TaskTimePoint deadline,
                           execution_contract::ExecutionDone done
                       ) { m_issued.push_back({std::move(invocation), deadline, std::move(done)}); };
        m_tasks = std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port));
    }
    void TearDown() override
    {
        m_tasks->Close();
        for (auto& issued : m_issued) {
            if (issued.done) {
                auto done = std::move(issued.done);
                done(ExecutionOutcome::Failed(execution_contract::ExecutionCode::kUnavailable, "关闭测试任务"));
            }
        }
        m_issued.clear();
        m_tasks.reset();
        m_inputs.reset();
        m_nodes->Stop();
        m_nodes.reset();
        std::filesystem::remove_all(m_directory);
    }
    execution_contract::ExecutionCall Invocation(const std::string& operation)
    {
        execution_contract::ExecutionCall value;
        value.target = {
            m_descriptor.release.pluginId, m_descriptor.release.version, m_descriptor.release.packageDigest
        };
        value.request.requestId = GenerateUuidV4();
        value.request.operation = operation;
        value.request.input = {"test.payload", 1, execution_contract::PayloadEncoding::kJson, {}};
        return value;
    }
    void StartRoot()
    {
        auto invocation = Invocation("workflow");
        const auto deadline = TaskTimePoint::clock::now() + 120s;
        const auto id = GenerateUuidV4();
        ASSERT_FALSE(m_tasks->AdmitRoot(id, invocation, deadline));
        m_tasks->ExecuteRoot(id, std::move(invocation), deadline, [](ExecutionOutcome) {});
        ASSERT_EQ(m_issued.size(), 1U);
    }
    std::string IssuedScope(std::size_t index) const
    {
        const auto& taskId = m_issued.at(index).invocation.binding.taskId;
        if (taskId.empty()) {
            throw std::logic_error("测试执行没有产生绑定scope");
        }
        return taskId;
    }
    void ConfigureInputStorage()
    {
        const auto controlId = GenerateUuidV4();
        data::ProducerDataOptions options;
        options.storage.directory = m_directory / "inputs";
        options.storage.maxTotalBytes = 4 * data::kChunkBytes;
        options.storage.maxResultBytes = 2 * data::kChunkBytes;
        options.storage.minFreeBytes = 0;
        m_inputs = std::make_unique<data::ProducerDataStore>(controlId, options);
        TaskExecutionPort port;
        port.execute = [this](
                           NodeDispatchTarget, BoundExecution invocation, TaskTimePoint deadline,
                           execution_contract::ExecutionDone done
                       ) { m_issued.push_back({std::move(invocation), deadline, std::move(done)}); };
        m_tasks = std::make_unique<TaskCoordinator>(
            controlId, *m_nodes, std::move(port), std::vector<TaskDependencyPolicy>{}, TaskCoordinatorOptions{},
            m_inputs.get()
        );
    }
    struct Issued
    {
        BoundExecution invocation;
        TaskTimePoint deadline;
        execution_contract::ExecutionDone done;
    };
    std::string m_endpoint = "127.0.0.1:9500";
    std::string m_nodeId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    PluginDefinition m_descriptor;
    std::filesystem::path m_directory;
    std::unique_ptr<NodeService> m_nodes;
    std::unique_ptr<data::ProducerDataStore> m_inputs;
    std::unique_ptr<TaskCoordinator> m_tasks;
    std::vector<Issued> m_issued;
};

TEST_F(TaskCoordinatorTest, BoundRootPublishesInputAndCancellationRevokesItsSource)
{
    ConfigureInputStorage();
    auto invocation = Invocation("workflow");
    invocation.request.input = {
        "test.payload", 1, execution_contract::PayloadEncoding::kJson, std::string(data::kInlineBytes + 1, 'x')
    };
    const auto id = GenerateUuidV4();
    const auto deadline = TaskTimePoint::clock::now() + 120s;
    ASSERT_FALSE(m_tasks->AdmitRoot(id, invocation, deadline));
    m_tasks->ExecuteRoot(id, std::move(invocation), deadline, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 1U);
    const auto* reference = m_issued[0].invocation.request.input.Reference();
    ASSERT_NE(reference, nullptr);
    EXPECT_EQ(reference->length, data::kInlineBytes + 1);
    EXPECT_EQ(m_inputs->Snapshot().objects, 1U);
    EXPECT_TRUE(m_tasks->CancelRoot(id, execution_contract::ExecutionCode::kCancelled));
    EXPECT_EQ(m_inputs->Snapshot().objects, 0U);
    EXPECT_EQ(m_tasks->Snapshot().awaitingExecutionExit, 1U);
}

TEST_F(TaskCoordinatorTest, FailedInputPublicationRejectsBeforeDispatchAndReturnsCallCredit)
{
    ConfigureInputStorage();
    m_inputs->Close();
    auto invocation = Invocation("workflow");
    invocation.request.input = {
        "test.payload", 1, execution_contract::PayloadEncoding::kJson, std::string(data::kInlineBytes + 1, 'x')
    };
    const auto id = GenerateUuidV4();
    const auto deadline = TaskTimePoint::clock::now() + 120s;
    ASSERT_FALSE(m_tasks->AdmitRoot(id, invocation, deadline));
    std::optional<ExecutionOutcome> result;
    m_tasks->ExecuteRoot(id, std::move(invocation), deadline, [&](ExecutionOutcome outcome) {
        result = std::move(outcome);
    });
    if (!result) {
        FAIL() << "输入发布失败必须交付拒绝结果";
        return;
    }
    EXPECT_EQ(result->Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_FALSE(result->ExecutionMayContinue());
    EXPECT_TRUE(m_issued.empty());
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 0U);
    m_tasks->FinishRoot(id);
    EXPECT_TRUE(m_tasks->WaitDrained(10ms));
}

TEST_F(TaskCoordinatorTest, CancelledChildRevokesOnlyItsPublishedInput)
{
    ConfigureInputStorage();
    StartRoot();
    auto child = test::Child(Invocation("compute"));
    child.callerTaskId = IssuedScope(0);
    child.request.input = {
        "test.payload", 1, execution_contract::PayloadEncoding::kJson, std::string(data::kInlineBytes + 1, 'x')
    };
    const auto requestId = child.request.requestId;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    EXPECT_NE(m_issued[1].invocation.request.input.Reference(), nullptr);
    EXPECT_EQ(m_inputs->Snapshot().objects, 1U);
    EXPECT_TRUE(m_tasks->CancelChild(IssuedScope(0), requestId));
    EXPECT_EQ(m_inputs->Snapshot().objects, 0U);
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
}

TEST_F(TaskCoordinatorTest, CancellingChildClosesDescendantsButPreservesRootAndSibling)
{
    auto cancelled = std::make_shared<std::vector<std::string>>();
    m_tasks->ConfigureLifecycle(
        [cancelled](const NodeDispatchTarget&, const std::string& taskId, execution_contract::ExecutionCode) {
            cancelled->push_back(taskId);
            return true;
        }
    );
    StartRoot();
    const auto root = IssuedScope(0);
    std::vector<execution_contract::ExecutionCode> outcomes;
    auto parent = test::Child(Invocation("workflow"));
    const auto requestId = parent.request.requestId;
    parent.callerTaskId = root;
    m_tasks->InvokeChild(std::move(parent), TaskTimePoint::clock::now() + 120s, [&](ExecutionOutcome result) {
        outcomes.push_back(result.Code());
    });
    ASSERT_EQ(m_issued.size(), 2U);
    const auto parentTaskId = IssuedScope(1);
    auto leaf = test::Child(Invocation("compute"));
    leaf.callerTaskId = parentTaskId;
    m_tasks->InvokeChild(std::move(leaf), TaskTimePoint::clock::now() + 120s, [&](ExecutionOutcome result) {
        outcomes.push_back(result.Code());
    });
    ASSERT_EQ(m_issued.size(), 3U);
    const auto leafScope = IssuedScope(2);
    auto sibling = test::Child(Invocation("workflow"));
    sibling.callerTaskId = root;
    m_tasks->InvokeChild(std::move(sibling), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 4U);
    EXPECT_TRUE(m_tasks->CancelChild(root, requestId));
    EXPECT_EQ(cancelled->size(), 2U);
    EXPECT_EQ(
        outcomes, (std::vector<execution_contract::ExecutionCode>(2, execution_contract::ExecutionCode::kCancelled))
    );
    auto rootMetadata = test::Authorization(m_issued[0].invocation);
    auto siblingMetadata = test::Authorization(m_issued[3].invocation);
    auto parentMetadata = test::Authorization(m_issued[1].invocation);
    auto leafMetadata = test::Authorization(m_issued[2].invocation);
    EXPECT_FALSE(test::Authorize(*m_tasks, rootMetadata, 0));
    EXPECT_FALSE(test::Authorize(*m_tasks, siblingMetadata, 0));
    EXPECT_TRUE(test::Authorize(*m_tasks, parentMetadata, 0));
    EXPECT_TRUE(test::Authorize(*m_tasks, leafMetadata, 0));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    EXPECT_TRUE(m_tasks->ReportExecutionExited(leafScope));
    m_issued[2].done = {};
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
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
    auto progress = m_tasks->RootProgress(m_issued[0].invocation.binding.rootTaskId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->completed, 2U);
    state.progress = execution_contract::ExecutionProgress{"Preparing", 0, 3, 1};
    EXPECT_TRUE(m_tasks->ReportExecutionState(state));
    progress = m_tasks->RootProgress(m_issued[0].invocation.binding.rootTaskId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->stage, "Calculating");
    auto old = state;
    old.taskId = GenerateUuidV4();
    old.progress = execution_contract::ExecutionProgress{"other", 0, 0, 9};
    EXPECT_FALSE(m_tasks->ReportExecutionState(old));
    auto child = test::Child(Invocation("compute"));
    child.callerTaskId = taskId;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 1s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    state.taskId = IssuedScope(1);
    state.progress = execution_contract::ExecutionProgress{"leaf", 1, 1, 10};
    EXPECT_TRUE(m_tasks->ReportExecutionState(state));
    progress = m_tasks->RootProgress(m_issued[0].invocation.binding.rootTaskId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->stage, "Calculating");
}
TEST_F(TaskCoordinatorTest, RejectionCallbackThrowingIsStillDeliveredOnce)
{
    int calls = 0;
    EXPECT_NO_THROW(m_tasks->ExecuteRoot(
        GenerateUuidV4(), Invocation("workflow"), TaskTimePoint::clock::now() + 1s,
        [&calls](ExecutionOutcome) {
            ++calls;
            throw std::runtime_error("回调异常");
        }
    ));
    EXPECT_EQ(calls, 1);
}

TEST_F(TaskCoordinatorTest, ChildCannotExtendShorterParentDeadline)
{
    StartRoot();
    auto parent = test::Child(Invocation("workflow"));
    parent.remainingTimeoutMs = 1000;
    parent.callerTaskId = m_issued[0].invocation.binding.taskId;
    const auto parentDeadline = TaskTimePoint::clock::now() + 1s;
    m_tasks->InvokeChild(std::move(parent), parentDeadline, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    auto child = test::Child(Invocation("compute"));
    child.remainingTimeoutMs = 120000;
    child.callerTaskId = m_issued[1].invocation.binding.taskId;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 3U);
    EXPECT_LE(m_issued[2].deadline, parentDeadline);
    auto metadata = test::Authorization(m_issued[2].invocation);
    metadata.remainingTimeoutMs = 120000;
    EXPECT_FALSE(test::Authorize(*m_tasks, metadata, 0));
    EXPECT_LE(metadata.remainingTimeoutMs, 1000U);
}
TEST_F(TaskCoordinatorTest, ExpiredShortParentCannotCreateMoreChildren)
{
    StartRoot();
    auto parent = test::Child(Invocation("workflow"));
    parent.callerTaskId = m_issued[0].invocation.binding.taskId;
    m_tasks->InvokeChild(std::move(parent), TaskTimePoint::clock::now() + 20ms, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    std::this_thread::sleep_for(30ms);
    auto child = test::Child(Invocation("compute"));
    child.callerTaskId = m_issued[1].invocation.binding.taskId;
    std::optional<ExecutionOutcome> rejected;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [&rejected](ExecutionOutcome result) {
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
    m_tasks->FinishRoot(m_issued[0].invocation.binding.rootTaskId);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    m_issued[0].done(test::Succeeded("完成"));
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    auto oldScope = taskId;
    oldScope = GenerateUuidV4();
    EXPECT_FALSE(m_tasks->ReportExecutionExited(oldScope));
    EXPECT_TRUE(m_tasks->ReportExecutionExited(taskId));
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    m_issued[0].done = {};
    EXPECT_EQ(m_tasks->Snapshot().rootTrees, 0U);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 0U);
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, RootAndChildKeepOwnBindingAndRetainCapacityUntilBothExitFacts)
{
    ASSERT_TRUE(m_nodes->RegisterNode(m_endpoint, m_nodeId, 3).accepted);
    StartRoot();
    const auto workflowScope = IssuedScope(0);
    auto child = test::Child(Invocation("compute"));
    child.callerTaskId = workflowScope;
    child.request.input.InlineData() = "子";
    child.maxResultBytes = 32;
    int childCompletions = 0;
    const auto deadline = TaskTimePoint::clock::now() + 120s;
    m_tasks->InvokeChild(std::move(child), deadline, [&](ExecutionOutcome) { ++childCompletions; });

    auto root = Invocation("compute_public");
    root.request.input.InlineData() = "root";
    root.maxResultBytes = 64;
    const auto rootId = GenerateUuidV4();
    ASSERT_FALSE(m_tasks->AdmitRoot(rootId, root, deadline));
    int rootCompletions = 0;
    m_tasks->ExecuteRoot(rootId, std::move(root), deadline, [&](ExecutionOutcome) { ++rootCompletions; });
    ASSERT_EQ(m_issued.size(), 3U);

    const auto childScope = IssuedScope(1);
    const auto rootScope = IssuedScope(2);
    EXPECT_EQ(m_issued[1].invocation.binding.rootTaskId, m_issued[0].invocation.binding.rootTaskId);
    EXPECT_EQ(m_issued[2].invocation.binding.rootTaskId, rootId);
    EXPECT_EQ(rootScope, rootId);
    EXPECT_NE(rootScope, childScope);
    for (const auto index : {1U, 2U}) {
        EXPECT_EQ(m_issued[index].invocation.binding.nodeInstanceId, m_nodeId);
        EXPECT_EQ(m_issued[index].invocation.binding.pluginInstanceId, m_pluginId);
        auto metadata = test::Authorization(m_issued[index].invocation);
        const auto inputBytes = metadata.inputBytes;
        EXPECT_FALSE(test::Authorize(*m_tasks, metadata, inputBytes));
        EXPECT_TRUE(test::Authorize(*m_tasks, metadata, inputBytes + 1));
        ++metadata.maxResultBytes;
        EXPECT_TRUE(test::Authorize(*m_tasks, metadata, inputBytes));
    }
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 2U);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 3U);
    const auto selection = execution_contract::MakePluginSelection(m_issued[2].invocation);
    const auto hasNodeCapacity = [&] {
        return std::holds_alternative<NodeReservation>(m_nodes->ReserveNode(selection, 0, 64));
    };
    EXPECT_FALSE(hasNodeCapacity());

    // 根执行先退出；逻辑完成后仍保留调用闭包，不能提前归还节点预留或 Compute 信用。
    m_tasks->FinishRoot(rootId);
    EXPECT_TRUE(m_tasks->ReportExecutionExited(rootScope));
    m_issued[2].done(test::Succeeded("完成"));
    EXPECT_EQ(rootCompletions, 1);
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 2U);
    EXPECT_FALSE(hasNodeCapacity());
    m_issued[2].done = {};
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    EXPECT_EQ(m_tasks->Snapshot().rootTrees, 1U);
    EXPECT_TRUE(hasNodeCapacity());
    auto freeSlot = m_nodes->ReserveNode(selection, 0, 64);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(freeSlot));

    // 子调用先清理传输尾部；准确执行退出到来后才归还剩余 Compute 信用。
    m_issued[1].done(test::Succeeded("完成"));
    m_issued[1].done = {};
    EXPECT_EQ(childCompletions, 1);
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    EXPECT_FALSE(hasNodeCapacity());
    EXPECT_TRUE(m_tasks->ReportExecutionExited(childScope));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
    EXPECT_EQ(m_tasks->Snapshot().activeCalls, 1U);
    EXPECT_TRUE(hasNodeCapacity());
}

TEST_F(TaskCoordinatorTest, UnknownExecutionKeepsGlobalRecordAdmissionClosed)
{
    TaskExecutionPort port;
    port.execute = [this](
                       NodeDispatchTarget, BoundExecution invocation, TaskTimePoint deadline,
                       execution_contract::ExecutionDone done
                   ) { m_issued.push_back({std::move(invocation), deadline, std::move(done)}); };
    m_tasks = std::make_unique<TaskCoordinator>(
        GenerateUuidV4(), *m_nodes, std::move(port), std::vector<TaskDependencyPolicy>{},
        TaskCoordinatorOptions{1, 1, 4}
    );
    StartRoot();
    const auto taskId = IssuedScope(0);
    m_tasks->FinishRoot(m_issued[0].invocation.binding.rootTaskId);
    auto completion = std::move(m_issued[0].done);
    completion(
        ExecutionOutcome::Failed(execution_contract::ExecutionCode::kTimeout, "执行尚未退出", {}, std::nullopt, true)
    );
    completion = {};
    EXPECT_FALSE(m_tasks->WaitDrained(1ms));
    auto next = Invocation("workflow");
    auto rejected = m_tasks->AdmitRoot(GenerateUuidV4(), next, TaskTimePoint::clock::now() + 120s);
    if (!rejected) {
        FAIL() << "必须返回拒绝结果";
        return;
    }
    EXPECT_EQ(rejected->Code(), execution_contract::ExecutionCode::kUnavailable);
    EXPECT_TRUE(m_tasks->ReportExecutionExited(taskId));
    EXPECT_FALSE(m_tasks->AdmitRoot(GenerateUuidV4(), next, TaskTimePoint::clock::now() + 120s));
}

TEST_F(TaskCoordinatorTest, LateNotStartedProofAfterCancellationReturnsCredit)
{
    StartRoot();
    auto child = test::Child(Invocation("compute"));
    child.callerTaskId = m_issued[0].invocation.binding.taskId;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    const auto taskId = IssuedScope(1);
    ASSERT_TRUE(
        m_tasks->CancelRoot(m_issued[0].invocation.binding.rootTaskId, execution_contract::ExecutionCode::kCancelled)
    );
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    auto rejected = ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInvalidArgument, "未发送执行");
    rejected.ConfirmNotStarted();
    auto late = std::move(m_issued[1].done);
    late(std::move(rejected));
    late = {};
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
}

TEST_F(TaskCoordinatorTest, CompletionCapturePreparationFailurePreservesDeliveryAndReservation)
{
    struct Completion
    {
        std::shared_ptr<bool> rejectCopy;
        int& notifications;
        Completion(std::shared_ptr<bool> reject, int& count)
            : rejectCopy(std::move(reject))
            , notifications(count)
        {
        }
        Completion(const Completion& source)
            : rejectCopy(source.rejectCopy)
            , notifications(source.notifications)
        {
            if (*rejectCopy) {
                throw std::runtime_error("测试完成捕获准备失败");
            }
        }
        void operator()(ExecutionOutcome outcome) const
        {
            ++notifications;
            EXPECT_EQ(outcome.Code(), execution_contract::ExecutionCode::kInternal);
            EXPECT_FALSE(outcome.ExecutionMayContinue());
        }
    };
    auto invocation = Invocation("compute_public");
    const auto deadline = TaskTimePoint::clock::now() + 1s;
    const auto id = GenerateUuidV4();
    ASSERT_FALSE(m_tasks->AdmitRoot(id, invocation, deadline));
    auto rejectCopy = std::make_shared<bool>(false);
    int notifications = 0;
    execution_contract::ExecutionDone done = Completion(rejectCopy, notifications);
    *rejectCopy = true;
    m_tasks->ExecuteRoot(id, std::move(invocation), deadline, std::move(done));
    EXPECT_EQ(notifications, 1);
    EXPECT_TRUE(m_issued.empty());
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
    m_tasks->FinishRoot(id);
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, DispatchBoundaryExceptionKeepsUnknownExecutionUntilAccurateExit)
{
    TaskExecutionPort port;
    port.execute = [](NodeDispatchTarget, BoundExecution, TaskTimePoint, execution_contract::ExecutionDone) {
        throw std::runtime_error("交付边界异常，无法证明执行是否开始");
    };
    m_tasks = std::make_unique<TaskCoordinator>(GenerateUuidV4(), *m_nodes, std::move(port));
    auto invocation = Invocation("compute_public");
    const auto deadline = TaskTimePoint::clock::now() + 1s;
    const auto id = GenerateUuidV4();
    ASSERT_FALSE(m_tasks->AdmitRoot(id, invocation, deadline));
    bool delivered = false;
    m_tasks->ExecuteRoot(id, std::move(invocation), deadline, [&](ExecutionOutcome outcome) {
        delivered = true;
        EXPECT_TRUE(outcome.ExecutionMayContinue());
        EXPECT_FALSE(outcome.WasNotStarted());
        m_tasks->FinishRoot(id);
    });
    EXPECT_TRUE(delivered);
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    EXPECT_FALSE(m_tasks->WaitDrained(0ms));
    EXPECT_TRUE(m_tasks->ReportExecutionExited(id));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
    EXPECT_TRUE(m_tasks->WaitDrained(0ms));
}

TEST_F(TaskCoordinatorTest, ComputeCreditRemainsUntilAccurateActualExit)
{
    TaskExecutionPort port;
    port.execute = [this](
                       NodeDispatchTarget, BoundExecution invocation, TaskTimePoint deadline,
                       execution_contract::ExecutionDone done
                   ) { m_issued.push_back({std::move(invocation), deadline, std::move(done)}); };
    m_tasks = std::make_unique<TaskCoordinator>(
        GenerateUuidV4(), *m_nodes, std::move(port), std::vector<TaskDependencyPolicy>{},
        TaskCoordinatorOptions{2, 8, 1}
    );
    StartRoot();
    auto child = test::Child(Invocation("compute"));
    child.callerTaskId = m_issued[0].invocation.binding.taskId;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ExecutionOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    const auto taskId = IssuedScope(1);
    auto completed = std::move(m_issued[1].done);
    completed(
        ExecutionOutcome::Failed(execution_contract::ExecutionCode::kTimeout, "执行尚未退出", {}, std::nullopt, true)
    );
    completed = {};
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    std::optional<ExecutionOutcome> rejected;
    auto second = test::Child(Invocation("compute"));
    second.callerTaskId = m_issued[0].invocation.binding.taskId;
    m_tasks->InvokeChild(std::move(second), TaskTimePoint::clock::now() + 120s, [&rejected](ExecutionOutcome value) {
        rejected = std::move(value);
    });
    if (!rejected) {
        FAIL() << "必须返回拒绝结果";
        return;
    }
    EXPECT_EQ(rejected->Code(), execution_contract::ExecutionCode::kUnavailable);
    auto stale = taskId;
    stale = GenerateUuidV4();
    EXPECT_FALSE(m_tasks->ReportExecutionExited(stale));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    EXPECT_TRUE(m_tasks->ReportExecutionExited(taskId));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
}

}  // namespace
}  // namespace dcp

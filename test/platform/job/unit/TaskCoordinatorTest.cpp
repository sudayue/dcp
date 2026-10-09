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

#include "infra/data/DataOptions.h"
#include "infra/data/ProducerDataStore.h"
#include "infra/identity/Uuid.h"
#include "job/TaskCoordinator.h"
#include "node/NodeService.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ChildOutcome;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;

class TaskCoordinatorTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-task-coordinator-" + GenerateUuidV4());
        m_nodes = std::make_unique<NodeService>(NodeServiceOptions{});
        ASSERT_TRUE(m_nodes->Start());
        m_descriptor.pluginId = "test.task";
        m_descriptor.displayName = "任务授权测试";
        m_descriptor.version = "1.0.0";
        m_descriptor.packageDigest.assign(64, 'a');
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
                             {{m_pluginId, "127.0.0.1:9501", "任务测试", MakePluginAdvertisement(m_descriptor)}},
                             1}
                        )
                        .accepted);
        TaskExecutionPort port;
        port.execute = [this](
                           NodeDispatchTarget, ExecutionInvocation invocation, TaskTimePoint deadline,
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
    ExecutionInvocation Invocation(const std::string& operation)
    {
        ExecutionInvocation value;
        value.target = {m_descriptor.pluginId, m_descriptor.version, m_descriptor.packageDigest};
        value.request.requestId = GenerateUuidV4();
        value.request.operation = operation;
        value.request.input = {"test.payload", 1, execution_contract::PayloadEncoding::kJson, {}};
        return value;
    }
    void StartRoot()
    {
        auto invocation = Invocation("workflow");
        const auto deadline = TaskTimePoint::clock::now() + 120s;
        ASSERT_FALSE(m_tasks->AdmitRoot(GenerateUuidV4(), invocation, deadline));
        m_tasks->ExecuteRoot(std::move(invocation), deadline, [](ExecutionOutcome) {});
        ASSERT_EQ(m_issued.size(), 1U);
    }
    execution_contract::TaskScope IssuedScope(std::size_t index) const
    {
        const auto& scope = m_issued.at(index).invocation.request.scope;
        if (!scope) {
            throw std::logic_error("测试执行没有产生绑定scope");
        }
        return *scope;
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
                           NodeDispatchTarget, ExecutionInvocation invocation, TaskTimePoint deadline,
                           execution_contract::ExecutionDone done
                       ) { m_issued.push_back({std::move(invocation), deadline, std::move(done)}); };
        m_tasks = std::make_unique<TaskCoordinator>(
            controlId, *m_nodes, std::move(port), std::vector<TaskDependencyPolicy>{}, TaskCoordinatorOptions{},
            m_inputs.get()
        );
    }
    struct Issued
    {
        ExecutionInvocation invocation;
        TaskTimePoint deadline;
        execution_contract::ExecutionDone done;
    };
    std::string m_endpoint = "127.0.0.1:9500";
    std::string m_nodeId = GenerateUuidV4();
    std::string m_pluginId = GenerateUuidV4();
    PluginDescriptor m_descriptor;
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
    m_tasks->ExecuteRoot(std::move(invocation), deadline, [](ExecutionOutcome) {});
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
    m_tasks->ExecuteRoot(std::move(invocation), deadline, [&](ExecutionOutcome outcome) {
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
    auto child = Invocation("compute");
    child.callerScope = IssuedScope(0);
    child.request.input = {
        "test.payload", 1, execution_contract::PayloadEncoding::kJson, std::string(data::kInlineBytes + 1, 'x')
    };
    const auto requestId = child.request.requestId;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ChildOutcome) {});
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
    m_tasks->ConfigureLifecycle([cancelled](
                                    const NodeDispatchTarget&, const execution_contract::TaskScope& scope,
                                    execution_contract::ExecutionCode
                                ) {
        cancelled->push_back(scope.taskId);
        return true;
    });
    StartRoot();
    const auto root = IssuedScope(0);
    std::vector<execution_contract::ExecutionCode> outcomes;
    auto parent = Invocation("workflow");
    const auto requestId = parent.request.requestId;
    parent.callerScope = root;
    m_tasks->InvokeChild(std::move(parent), TaskTimePoint::clock::now() + 120s, [&](ChildOutcome result) {
        outcomes.push_back(result.outcome.Code());
    });
    ASSERT_EQ(m_issued.size(), 2U);
    const auto parentScope = IssuedScope(1);
    auto leaf = Invocation("compute");
    leaf.callerScope = parentScope;
    m_tasks->InvokeChild(std::move(leaf), TaskTimePoint::clock::now() + 120s, [&](ChildOutcome result) {
        outcomes.push_back(result.outcome.Code());
    });
    ASSERT_EQ(m_issued.size(), 3U);
    const auto leafScope = IssuedScope(2);
    auto sibling = Invocation("workflow");
    sibling.callerScope = root;
    m_tasks->InvokeChild(std::move(sibling), TaskTimePoint::clock::now() + 120s, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 4U);
    EXPECT_TRUE(m_tasks->CancelChild(root, requestId));
    EXPECT_EQ(cancelled->size(), 2U);
    EXPECT_EQ(
        outcomes, (std::vector<execution_contract::ExecutionCode>(2, execution_contract::ExecutionCode::kCancelled))
    );
    auto rootMetadata = m_issued[0].invocation;
    auto siblingMetadata = m_issued[3].invocation;
    auto parentMetadata = m_issued[1].invocation;
    auto leafMetadata = m_issued[2].invocation;
    EXPECT_FALSE(m_tasks->AuthorizeExecution(rootMetadata, 0));
    EXPECT_FALSE(m_tasks->AuthorizeExecution(siblingMetadata, 0));
    EXPECT_TRUE(m_tasks->AuthorizeExecution(parentMetadata, 0));
    EXPECT_TRUE(m_tasks->AuthorizeExecution(leafMetadata, 0));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    EXPECT_TRUE(m_tasks->ReportExecutionExited(leafScope));
    m_issued[2].done = {};
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
}

TEST_F(TaskCoordinatorTest, OnlyExactRootScopeCanUpdateLatestProgressAndLateVersionsAreIgnored)
{
    StartRoot();
    const auto scope = IssuedScope(0);
    execution_contract::ExecutionState state{
        scope,
        execution_contract::ExecutionPhase::kAccepted,
        {},
        {},
        execution_contract::ExecutionProgress{"Calculating", 2, 3, 2}
    };
    EXPECT_TRUE(m_tasks->ReportExecutionState(state));
    auto progress = m_tasks->RootProgress(scope.rootTaskId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->completed, 2U);
    state.progress = execution_contract::ExecutionProgress{"Preparing", 0, 3, 1};
    EXPECT_TRUE(m_tasks->ReportExecutionState(state));
    progress = m_tasks->RootProgress(scope.rootTaskId);
    ASSERT_TRUE(progress);
    if (!progress) {
        return;
    }
    EXPECT_EQ(progress->stage, "Calculating");
    auto old = state;
    old.scope.pluginInstanceId = GenerateUuidV4();
    old.progress = execution_contract::ExecutionProgress{"other", 0, 0, 9};
    EXPECT_FALSE(m_tasks->ReportExecutionState(old));
    auto child = Invocation("compute");
    child.callerScope = scope;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 1s, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    state.scope = IssuedScope(1);
    state.progress = execution_contract::ExecutionProgress{"leaf", 1, 1, 10};
    EXPECT_TRUE(m_tasks->ReportExecutionState(state));
    progress = m_tasks->RootProgress(scope.rootTaskId);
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
        Invocation("workflow"), TaskTimePoint::clock::now() + 1s,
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
    auto parent = Invocation("workflow");
    parent.remainingTimeoutMs = 1000;
    parent.callerScope = m_issued[0].invocation.request.scope;
    const auto parentDeadline = TaskTimePoint::clock::now() + 1s;
    m_tasks->InvokeChild(std::move(parent), parentDeadline, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    auto child = Invocation("compute");
    child.remainingTimeoutMs = 120000;
    child.callerScope = m_issued[1].invocation.request.scope;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 3U);
    EXPECT_LE(m_issued[2].deadline, parentDeadline);
    auto metadata = m_issued[2].invocation;
    metadata.remainingTimeoutMs = 120000;
    EXPECT_FALSE(m_tasks->AuthorizeExecution(metadata, 0));
    EXPECT_LE(metadata.remainingTimeoutMs, 1000U);
}
TEST_F(TaskCoordinatorTest, ExpiredShortParentCannotCreateMoreChildren)
{
    StartRoot();
    auto parent = Invocation("workflow");
    parent.callerScope = m_issued[0].invocation.request.scope;
    m_tasks->InvokeChild(std::move(parent), TaskTimePoint::clock::now() + 20ms, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    std::this_thread::sleep_for(30ms);
    auto child = Invocation("compute");
    child.callerScope = m_issued[1].invocation.request.scope;
    std::optional<ChildOutcome> rejected;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [&rejected](ChildOutcome result) {
        rejected = std::move(result);
    });
    if (!rejected) {
        FAIL() << "必须返回拒绝结果";
        return;
    }
    EXPECT_EQ(rejected->outcome.Code(), execution_contract::ExecutionCode::kTimeout);
    EXPECT_EQ(m_issued.size(), 2U);
}

TEST_F(TaskCoordinatorTest, RootCompletionRetainsRecordsUntilExecutionAndCallbackExit)
{
    StartRoot();
    const auto scope = IssuedScope(0);
    m_tasks->FinishRoot(scope.rootTaskId);
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    m_issued[0].done(ExecutionOutcome::Succeeded("完成"));
    EXPECT_EQ(m_tasks->Snapshot().taskRecords, 1U);
    auto oldScope = scope;
    oldScope.pluginInstanceId = GenerateUuidV4();
    EXPECT_FALSE(m_tasks->ReportExecutionExited(oldScope));
    EXPECT_TRUE(m_tasks->ReportExecutionExited(scope));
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
    auto child = Invocation("compute");
    child.callerScope = workflowScope;
    child.request.input.body = std::string("子");
    child.maxResultBytes = 32;
    int childCompletions = 0;
    const auto deadline = TaskTimePoint::clock::now() + 120s;
    m_tasks->InvokeChild(std::move(child), deadline, [&](ChildOutcome) { ++childCompletions; });

    auto root = Invocation("compute_public");
    root.request.input.body = std::string("root");
    root.maxResultBytes = 64;
    const auto rootId = GenerateUuidV4();
    ASSERT_FALSE(m_tasks->AdmitRoot(rootId, root, deadline));
    int rootCompletions = 0;
    m_tasks->ExecuteRoot(std::move(root), deadline, [&](ExecutionOutcome) { ++rootCompletions; });
    ASSERT_EQ(m_issued.size(), 3U);

    const auto childScope = IssuedScope(1);
    const auto rootScope = IssuedScope(2);
    EXPECT_EQ(childScope.rootTaskId, workflowScope.rootTaskId);
    EXPECT_EQ(childScope.parentTaskId, workflowScope.taskId);
    EXPECT_EQ(childScope.depth, 1U);
    EXPECT_EQ(rootScope.rootTaskId, rootId);
    EXPECT_EQ(rootScope.taskId, rootId);
    EXPECT_TRUE(rootScope.parentTaskId.empty());
    EXPECT_EQ(rootScope.depth, 0U);
    EXPECT_NE(rootScope.scopeId, childScope.scopeId);
    for (const auto index : {1U, 2U}) {
        const auto scope = IssuedScope(index);
        EXPECT_EQ(scope.nodeInstanceId, m_nodeId);
        EXPECT_EQ(scope.pluginInstanceId, m_pluginId);
        auto metadata = m_issued[index].invocation;
        const auto inputBytes = metadata.request.input.ByteSize();
        EXPECT_FALSE(m_tasks->AuthorizeExecution(metadata, inputBytes));
        EXPECT_TRUE(m_tasks->AuthorizeExecution(metadata, inputBytes + 1));
        ++metadata.maxResultBytes;
        EXPECT_TRUE(m_tasks->AuthorizeExecution(metadata, inputBytes));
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
    m_issued[2].done(ExecutionOutcome::Succeeded("完成"));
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
    m_issued[1].done(ExecutionOutcome::Succeeded("完成"));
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
                       NodeDispatchTarget, ExecutionInvocation invocation, TaskTimePoint deadline,
                       execution_contract::ExecutionDone done
                   ) { m_issued.push_back({std::move(invocation), deadline, std::move(done)}); };
    m_tasks = std::make_unique<TaskCoordinator>(
        GenerateUuidV4(), *m_nodes, std::move(port), std::vector<TaskDependencyPolicy>{},
        TaskCoordinatorOptions{1, 1, 4}
    );
    StartRoot();
    const auto scope = IssuedScope(0);
    m_tasks->FinishRoot(scope.rootTaskId);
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
    EXPECT_TRUE(m_tasks->ReportExecutionExited(scope));
    EXPECT_FALSE(m_tasks->AdmitRoot(GenerateUuidV4(), next, TaskTimePoint::clock::now() + 120s));
}

TEST_F(TaskCoordinatorTest, LateNotStartedProofAfterCancellationReturnsCredit)
{
    StartRoot();
    auto child = Invocation("compute");
    child.callerScope = m_issued[0].invocation.request.scope;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    const auto scope = IssuedScope(1);
    ASSERT_TRUE(m_tasks->CancelRoot(scope.rootTaskId, execution_contract::ExecutionCode::kCancelled));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    auto rejected = ExecutionOutcome::Failed(execution_contract::ExecutionCode::kInvalidArgument, "未发送执行");
    rejected.ConfirmNotStarted();
    auto late = std::move(m_issued[1].done);
    late(std::move(rejected));
    late = {};
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
}

TEST_F(TaskCoordinatorTest, ComputeCreditRemainsUntilAccurateActualExit)
{
    TaskExecutionPort port;
    port.execute = [this](
                       NodeDispatchTarget, ExecutionInvocation invocation, TaskTimePoint deadline,
                       execution_contract::ExecutionDone done
                   ) { m_issued.push_back({std::move(invocation), deadline, std::move(done)}); };
    m_tasks = std::make_unique<TaskCoordinator>(
        GenerateUuidV4(), *m_nodes, std::move(port), std::vector<TaskDependencyPolicy>{},
        TaskCoordinatorOptions{2, 8, 1}
    );
    StartRoot();
    auto child = Invocation("compute");
    child.callerScope = m_issued[0].invocation.request.scope;
    m_tasks->InvokeChild(std::move(child), TaskTimePoint::clock::now() + 120s, [](ChildOutcome) {});
    ASSERT_EQ(m_issued.size(), 2U);
    const auto scope = IssuedScope(1);
    auto completed = std::move(m_issued[1].done);
    completed(
        ExecutionOutcome::Failed(execution_contract::ExecutionCode::kTimeout, "执行尚未退出", {}, std::nullopt, true)
    );
    completed = {};
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    std::optional<ChildOutcome> rejected;
    auto second = Invocation("compute");
    second.callerScope = m_issued[0].invocation.request.scope;
    m_tasks->InvokeChild(std::move(second), TaskTimePoint::clock::now() + 120s, [&rejected](ChildOutcome value) {
        rejected = std::move(value);
    });
    if (!rejected) {
        FAIL() << "必须返回拒绝结果";
        return;
    }
    EXPECT_EQ(rejected->outcome.Code(), execution_contract::ExecutionCode::kUnavailable);
    auto stale = scope;
    stale.nodeInstanceId = GenerateUuidV4();
    EXPECT_FALSE(m_tasks->ReportExecutionExited(stale));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 1U);
    EXPECT_TRUE(m_tasks->ReportExecutionExited(scope));
    EXPECT_EQ(m_tasks->Snapshot().computeInvocations, 0U);
}

}  // namespace
}  // namespace dcp

#include <chrono>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "task/TaskTree.h"

namespace dcp::platform {
namespace {
using namespace std::chrono_literals;
dcp::PluginRelease Release(std::string pluginId = "test.workflow")
{
    return {std::move(pluginId), "4.0.0"};
}
std::shared_ptr<const TaskExecutionBinding> Binding(
    const TaskTree& tree, const std::string& taskId, std::string control = "control", std::string node = "node",
    std::string plugin = "plugin"
)
{
    const auto task = tree.Find(taskId);
    const auto release = task == tree.End() ? Release() : task->Release();
    PluginOperation operation;
    if (task != tree.End()) {
        operation = {task->OperationName(), PayloadEncoding::kJson, PayloadEncoding::kJson};
    }
    const EnabledOperation enabledOperation{operation, 1024, 1024};
    NodeDispatchTarget target{"endpoint", node, release, enabledOperation, plugin};
    execution_contract::ExecutionAssignment assignment{
        {release, operation.name},
        {taskId, tree.RootTaskId(), std::move(control), std::move(node), std::move(plugin)},
        task == tree.End() ? "" : task->RequestId(),
        PayloadEncoding::kJson
    };
    return std::make_shared<const TaskExecutionBinding>(TaskExecutionBinding{std::move(assignment), std::move(target)});
}
std::shared_ptr<const PluginReleaseSnapshot> Snapshot()
{
    return std::make_shared<const PluginReleaseSnapshot>(PluginReleaseSnapshot{{Release().pluginId, Release()}});
}
constexpr TaskTimePoint kNow{};
TEST(TaskTreeTest, OperationEqualityUsesExactName)
{
    const TaskOperation operation{"workflow.run"};
    EXPECT_EQ(operation, (TaskOperation{"workflow.run"}));
    EXPECT_NE(operation, (TaskOperation{"workflow.run.extra"}));
    EXPECT_NE(operation, TaskOperation{});
}

TEST(TaskTreeTest, FrozenReleaseAndStableNodesSurviveInsertion)
{
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, Snapshot());
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    const auto root = tree.Find("root");
    ASSERT_NE(root, tree.End());
    for (int index = 0; index < 100; ++index) {
        const auto id = "child-" + std::to_string(index);
        const auto admitted = tree.AdmitChild({"root", id, id, Release(), {"compute.run"}, kNow + 2s}, kNow);
        ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(admitted));
        EXPECT_EQ(std::get<ChildTaskAdmission>(admitted).target, Release());
        EXPECT_EQ(tree.Find(id)->deadline, kNow + 1s);
        EXPECT_EQ(root, tree.Find("root"));
    }
    EXPECT_EQ(tree.CreatedTasks(), 101U);
    EXPECT_EQ(tree.Subtree("root").size(), 101U);
    EXPECT_EQ(tree.Find("unknown"), tree.End());
    EXPECT_TRUE(tree.Subtree("unknown").empty());
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(
            tree.AdmitChild({"root", "unknown", "request", Release("test.unknown"), {"compute.run"}, kNow + 1s}, kNow)
        ),
        TaskAdmissionFailure::kReleaseMismatch
    );
    auto changed = Release();
    changed.version += "+other";
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(
            tree.AdmitChild({"root", "bad", "request", changed, {"compute.run"}, kNow + 1s}, kNow)
        ),
        TaskAdmissionFailure::kReleaseMismatch
    );
}
TEST(TaskTreeTest, WideTreeKeepsRelationsAtCapacityThroughRollbackAndCancellation)
{
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, Snapshot());
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    const auto root = tree.Find("root");
    std::vector<std::string> expected{"root"};
    for (std::size_t index = 1; index < 1024; ++index) {
        const auto id = "child-" + std::to_string(index);
        ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
            tree.AdmitChild({"root", id, "batch", Release(), {"compute.run"}, kNow + 1s}, kNow)
        ));
        expected.push_back(id);
    }
    EXPECT_EQ(root, tree.Find("root"));
    EXPECT_EQ(tree.CreatedTasks(), 1024U);
    EXPECT_EQ(tree.Subtree("root"), expected);
    const auto rejected = tree.AdmitChild({"root", "overflow", "batch", Release(), {"compute.run"}, kNow + 1s}, kNow);
    ASSERT_TRUE(std::holds_alternative<TaskAdmissionFailure>(rejected));
    EXPECT_EQ(std::get<TaskAdmissionFailure>(rejected), TaskAdmissionFailure::kCapacity);
    EXPECT_EQ(tree.Find("overflow"), tree.End());

    ASSERT_TRUE(tree.DiscardUnboundTask("child-512"));
    expected.erase(expected.begin() + 512);
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
        tree.AdmitChild({"root", "replacement", "batch", Release(), {"compute.run"}, kNow + 1s}, kNow)
    ));
    expected.push_back("replacement");
    EXPECT_EQ(tree.Subtree("root"), expected);
    for (std::size_t index = 1; index < expected.size(); ++index) {
        ASSERT_TRUE(tree.BindExecution(Binding(tree, expected[index])));
    }
    EXPECT_EQ(tree.OpenTasks(), 1024U);
    const auto cancelled = tree.CancelChildCalls("root", "batch", kNow);
    ASSERT_TRUE(std::holds_alternative<std::vector<std::string>>(cancelled));
    EXPECT_EQ(
        std::get<std::vector<std::string>>(cancelled), (std::vector<std::string>(expected.begin() + 1, expected.end()))
    );
    EXPECT_EQ(tree.OpenTasks(), 1U);
    EXPECT_EQ(tree.CreatedTasks(), 1024U);
    EXPECT_FALSE(tree.ValidateBoundTask("root", kNow));
}

TEST(TaskTreeTest, OneBindingAndExactExecutionContract)
{
    const TaskOperation operation{"workflow.run"};
    TaskTree tree({"root", "root-request", Release(), operation, kNow + 1s}, Snapshot());
    EXPECT_EQ(tree.ValidateBoundTask("root", kNow), TaskAdmissionFailure::kInvalidCaller);
    EXPECT_FALSE(tree.BindExecution(Binding(tree, "unknown")));
    EXPECT_FALSE(tree.BindExecution(Binding(tree, "root", "", "node", "plugin")));
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    EXPECT_FALSE(tree.BindExecution(Binding(tree, "root", "control", "other-node", "other-plugin")));
    EXPECT_FALSE(tree.ValidateExecution("root", Release(), operation, kNow));
    EXPECT_EQ(tree.ValidateExecution("root", Release(), {"other"}, kNow), TaskAdmissionFailure::kReleaseMismatch);
    EXPECT_FALSE(tree.ValidateExecution("root", Release(), {operation.name}, kNow));
    EXPECT_EQ(
        tree.ValidateExecution("root", {"test.workflow", {}}, operation, kNow), TaskAdmissionFailure::kReleaseMismatch
    );
    EXPECT_FALSE(tree.CloseTask("unknown"));
    ASSERT_TRUE(tree.CloseTask("root"));
    EXPECT_FALSE(tree.CloseTask("root"));
    EXPECT_EQ(tree.ValidateBoundTask("root", kNow), TaskAdmissionFailure::kClosed);
    EXPECT_EQ(tree.OpenTasks(), 0U);
    EXPECT_NE(tree.Find("root"), tree.End());
}

TEST(TaskTreeTest, BindingCommitsOneImmutableDescriptionAndRejectsMismatchedFacts)
{
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, Snapshot());
    const auto node = tree.Find("root");
    const auto* stableId = &tree.RootTaskId();
    const auto valid = Binding(tree, "root");
    auto wrongRequest = *valid;
    wrongRequest.assignment.requestId = "another-request";
    EXPECT_FALSE(tree.BindExecution(std::make_shared<const TaskExecutionBinding>(std::move(wrongRequest))));
    auto wrongOperation = *valid;
    wrongOperation.target.operation.operation.name = "another-operation";
    EXPECT_FALSE(tree.BindExecution(std::make_shared<const TaskExecutionBinding>(std::move(wrongOperation))));
    auto wrongInstance = *valid;
    wrongInstance.assignment.binding.pluginInstanceId = "another-instance";
    EXPECT_FALSE(tree.BindExecution(std::make_shared<const TaskExecutionBinding>(std::move(wrongInstance))));
    EXPECT_FALSE(node->Binding());
    EXPECT_EQ(node->OperationName(), "workflow.run");
    ASSERT_TRUE(tree.BindExecution(valid));
    EXPECT_EQ(node->Binding(), valid);
    EXPECT_EQ(stableId, &tree.RootTaskId());
    EXPECT_EQ(&node->Binding()->assignment, &valid->assignment);
    tree.Close();
    EXPECT_EQ(node->Binding(), valid);
    EXPECT_EQ(node->RequestId(), "root-request");
    EXPECT_EQ(node->OperationName(), "workflow.run");
}

TEST(TaskTreeTest, DiscardUnboundLeafRestoresCapacityWithoutRemovingBoundTasks)
{
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, Snapshot(), {8, 2});
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
        tree.AdmitChild({"root", "pending", "request", Release(), {"compute.run"}, kNow + 1s}, kNow)
    ));
    EXPECT_FALSE(tree.DiscardUnboundTask("root"));
    EXPECT_TRUE(tree.DiscardUnboundTask("pending"));
    EXPECT_EQ(tree.CreatedTasks(), 1U);
    EXPECT_EQ(tree.Find("pending"), tree.End());
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
        tree.AdmitChild({"root", "bound", "request", Release(), {"compute.run"}, kNow + 1s}, kNow)
    ));
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "bound")));
    EXPECT_FALSE(tree.DiscardUnboundTask("bound"));
    EXPECT_EQ(tree.Subtree("root").size(), 2U);
}
TEST(TaskTreeTest, EveryBoundOperationCanSpawnAndFinishedNodesStillCount)
{
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, Snapshot(), {8, 2});
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
        tree.AdmitChild({"root", "child", "request", Release(), {"compute.run"}, kNow + 1s}, kNow)
    ));
    EXPECT_FALSE(tree.BindExecution(Binding(tree, "child", "other-control", "node", "plugin")));
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "child")));
    EXPECT_FALSE(tree.ValidateBoundTask("child", kNow));
    ASSERT_TRUE(tree.CloseTask("child"));
    EXPECT_EQ(tree.CreatedTasks(), 2U);
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(
            tree.AdmitChild({"root", "second", "request2", Release(), {"compute.run"}, kNow + 1s}, kNow)
        ),
        TaskAdmissionFailure::kCapacity
    );
}
TEST(TaskTreeTest, DeadlineDepthDuplicateAndCloseDoNotPartiallyAdmit)
{
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, Snapshot(), {1, 1024});
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
        tree.AdmitChild({"root", "child", "request", Release(), {"workflow.run"}, kNow + 500ms}, kNow)
    ));
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "child")));
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(
            tree.AdmitChild({"child", "grandchild", "request", Release(), {"compute.run"}, kNow + 1s}, kNow)
        ),
        TaskAdmissionFailure::kDepth
    );
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(
            tree.AdmitChild({"root", "child", "again", Release(), {"compute.run"}, kNow + 1s}, kNow)
        ),
        TaskAdmissionFailure::kDuplicateTask
    );
    EXPECT_EQ(tree.ValidateBoundTask("child", kNow + 500ms), TaskAdmissionFailure::kDeadline);
    EXPECT_EQ(tree.ValidateBoundTask("root", kNow + 1s), TaskAdmissionFailure::kDeadline);
    EXPECT_EQ(tree.CreatedTasks(), 2U);
    tree.Close();
    EXPECT_EQ(tree.OpenTasks(), 2U);
    EXPECT_EQ(tree.ValidateBoundTask("root", kNow), TaskAdmissionFailure::kClosed);
    EXPECT_TRUE(tree.CloseTask("child"));
}
TEST(TaskTreeTest, CancellationTraversesOnlyMatchingSubtreesAndPreventsLaterAdmission)
{
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, Snapshot());
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    for (const auto& id : {"branch", "sibling"}) {
        ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
            tree.AdmitChild({"root", id, id, Release(), {"workflow.run"}, kNow + 1s}, kNow)
        ));
        ASSERT_TRUE(tree.BindExecution(Binding(tree, id)));
    }
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
        tree.AdmitChild({"branch", "leaf", "leaf-request", Release(), {"compute.run"}, kNow + 1s}, kNow)
    ));
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "leaf")));
    ASSERT_TRUE(tree.CloseTask("leaf"));
    auto cancelled = tree.CancelChildCalls("root", "branch", kNow);
    ASSERT_TRUE(std::holds_alternative<std::vector<std::string>>(cancelled));
    EXPECT_EQ(std::get<std::vector<std::string>>(cancelled), (std::vector<std::string>{"branch", "leaf"}));
    EXPECT_FALSE(tree.ValidateBoundTask("sibling", kNow));
    EXPECT_EQ(tree.ValidateBoundTask("branch", kNow), TaskAdmissionFailure::kInvalidCaller);
    EXPECT_EQ(tree.CreatedTasks(), 4U);
    EXPECT_TRUE(std::holds_alternative<std::vector<std::string>>(tree.CancelChildCalls("root", "future", kNow)));
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(
            tree.AdmitChild({"root", "new", "future", Release(), {"compute.run"}, kNow + 1s}, kNow)
        ),
        TaskAdmissionFailure::kCancelled
    );
    EXPECT_EQ(tree.CreatedTasks(), 4U);
}

TEST(TaskTreeTest, EntireTreeSharesTheRootReleaseSnapshot)
{
    auto releases = std::make_shared<PluginReleaseSnapshot>();
    releases->emplace("test.workflow", Release());
    auto childRelease = Release("test.other");
    childRelease.version = "5.0.0";
    childRelease.version += "+other";
    releases->emplace(childRelease.pluginId, childRelease);
    const std::shared_ptr<const PluginReleaseSnapshot> snapshot = releases;
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, snapshot);
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    const auto admitted =
        tree.AdmitChild({"root", "child", "request", childRelease, {"workflow.run"}, kNow + 1s}, kNow);
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(admitted));
    EXPECT_EQ(std::get<ChildTaskAdmission>(admitted).target, childRelease);
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "child")));
    const auto grandchild =
        tree.AdmitChild({"child", "grandchild", "grandchild-request", childRelease, {"compute.run"}, kNow + 1s}, kNow);
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(grandchild));
    EXPECT_EQ(std::get<ChildTaskAdmission>(grandchild).target, childRelease);
    auto changed = childRelease;
    changed.version = "6.0.0";
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(
            tree.AdmitChild({"root", "changed", "changed-request", changed, {"compute.run"}, kNow + 1s}, kNow)
        ),
        TaskAdmissionFailure::kReleaseMismatch
    );
}
TEST(TaskTreeTest, CorrelationIdsAreMatchedAsOpaqueValues)
{
    TaskTree tree({"root", "root-request", Release(), {"workflow.run"}, kNow + 1s}, Snapshot());
    ASSERT_TRUE(tree.BindExecution(Binding(tree, "root")));
    const std::vector<std::string> requestIds{"has space", "line\nbreak", std::string("a\0b", 3), "关联编号"};
    for (const auto& id : requestIds) {
        EXPECT_FALSE(tree.ValidateChildCall("root", id, kNow));
        EXPECT_TRUE(std::holds_alternative<std::vector<std::string>>(tree.CancelChildCalls("root", id, kNow)));
        EXPECT_EQ(tree.ValidateChildCall("root", id, kNow), TaskAdmissionFailure::kCancelled);
    }
    EXPECT_FALSE(tree.ValidateChildCall("root", "a", kNow));
    EXPECT_FALSE(tree.ValidateChildCall("root", "other-request", kNow));
    for (std::size_t index = requestIds.size(); index < 1024; ++index) {
        EXPECT_TRUE(std::holds_alternative<std::vector<std::string>>(
            tree.CancelChildCalls("root", "cancel-" + std::to_string(index), kNow)
        ));
    }
    const auto overflow = tree.CancelChildCalls("root", "overflow", kNow);
    ASSERT_TRUE(std::holds_alternative<TaskAdmissionFailure>(overflow));
    EXPECT_EQ(std::get<TaskAdmissionFailure>(overflow), TaskAdmissionFailure::kCapacity);
    EXPECT_TRUE(std::holds_alternative<std::vector<std::string>>(tree.CancelChildCalls("root", requestIds.front(), kNow)
    ));
}
}  // namespace
}  // namespace dcp::platform

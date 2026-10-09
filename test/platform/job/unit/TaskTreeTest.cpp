#include <chrono>
#include <string>
#include <utility>
#include <variant>

#include <gtest/gtest.h>

#include "job/TaskTree.h"

namespace dcp::platform {
namespace {
using namespace std::chrono_literals;

execution_contract::ExecutionTarget Release(std::string pluginId = "test.workflow")
{
    return {std::move(pluginId), "4.0.0", std::string(64, 'a')};
}

execution_contract::TaskScope Root()
{
    return {"root",
            "root",
            {},
            "scope",
            "control-instance",
            "node-instance",
            "plugin-instance",
            PluginOperationKind::kWorkflow,
            0};
}

TEST(TaskTreeTest, InheritsFrozenReleaseAndRejectsUnconfiguredDependency)
{
    const auto now = TaskTimePoint{};
    TaskTree tree(
        "root", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, {Release("test.other")}, now + 1s
    );
    const auto root = Root();
    ASSERT_TRUE(
        tree.SelectDestination(root.taskId, {root.controlInstanceId, root.nodeInstanceId, root.pluginInstanceId})
    );
    ASSERT_TRUE(tree.BindScope(root));
    auto admitted =
        tree.AdmitChild(root, "first", {"test.workflow", {}, {}}, {"compute.run", PluginOperationKind::kCompute}, now);
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(admitted));
    EXPECT_EQ(std::get<ChildTaskAdmission>(admitted).target.version, "4.0.0");
    EXPECT_EQ(std::get<ChildTaskAdmission>(admitted).parentTaskId, "root");
    auto changed = Release();
    changed.packageDigest.assign(64, 'b');
    EXPECT_EQ(
        std::get<TaskScopeFailure>(
            tree.AdmitChild(root, "bad-release", changed, {"compute.run", PluginOperationKind::kCompute}, now)
        ),
        TaskScopeFailure::kReleaseMismatch
    );
    EXPECT_EQ(
        std::get<TaskScopeFailure>(tree.AdmitChild(
            root, "unknown", Release("test.unknown"), {"compute.run", PluginOperationKind::kCompute}, now
        )),
        TaskScopeFailure::kReleaseMismatch
    );
    EXPECT_EQ(tree.CreatedTasks(), 2U);
}

TEST(TaskTreeTest, CompleteBindingPreventsForgedParentAndLateClose)
{
    const auto now = TaskTimePoint{};
    TaskTree tree("root", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, {}, now + 1s);
    const auto root = Root();
    ASSERT_TRUE(
        tree.SelectDestination(root.taskId, {root.controlInstanceId, root.nodeInstanceId, root.pluginInstanceId})
    );
    ASSERT_TRUE(tree.BindScope(root));
    auto old = root;
    old.pluginInstanceId = "old-plugin-instance";
    EXPECT_FALSE(tree.CloseScope(old));
    EXPECT_EQ(
        std::get<TaskScopeFailure>(
            tree.AdmitChild(old, "child", Release(), {"compute.run", PluginOperationKind::kCompute}, now)
        ),
        TaskScopeFailure::kInvalidCaller
    );
    EXPECT_EQ(tree.OpenScopes(), 1U);
    EXPECT_TRUE(tree.CloseScope(root));
    EXPECT_EQ(
        std::get<TaskScopeFailure>(
            tree.AdmitChild(root, "child", Release(), {"compute.run", PluginOperationKind::kCompute}, now)
        ),
        TaskScopeFailure::kClosed
    );
    EXPECT_EQ(tree.OpenScopes(), 0U);
}

TEST(TaskTreeTest, ExecutionAuthorizationRequiresExactReleaseAndOperation)
{
    const auto now = TaskTimePoint{};
    const auto release = Release();
    const TaskOperation operation{"workflow.run", PluginOperationKind::kWorkflow};
    TaskTree tree("root", release, operation, {}, now + 1s);
    const auto root = Root();
    ASSERT_TRUE(
        tree.SelectDestination(root.taskId, {root.controlInstanceId, root.nodeInstanceId, root.pluginInstanceId})
    );
    ASSERT_TRUE(tree.BindScope(root));
    const auto copiedOperation = operation;
    EXPECT_EQ(operation, copiedOperation);
    EXPECT_FALSE(operation != copiedOperation);
    EXPECT_FALSE(tree.ValidateExecution(root, release, copiedOperation, now));

    for (const TaskOperation& changed :
         {TaskOperation{"other.run", operation.kind}, TaskOperation{operation.name, PluginOperationKind::kCompute}}) {
        EXPECT_NE(operation, changed);
        EXPECT_FALSE(operation == changed);
        EXPECT_EQ(tree.ValidateExecution(root, release, changed, now), TaskScopeFailure::kReleaseMismatch);
    }
    // 子任务准入可继承省略的发布字段；已绑定执行的授权必须提交完整冻结发布。
    EXPECT_EQ(
        tree.ValidateExecution(root, {release.pluginId, {}, {}}, operation, now), TaskScopeFailure::kReleaseMismatch
    );
    EXPECT_FALSE(tree.ValidateExecution(root, release, operation, now));
}

TEST(TaskTreeTest, FinishedTasksStillCountAndComputeCannotSpawnChildren)
{
    const auto now = TaskTimePoint{};
    TaskTree tree("root", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, {}, now + 1s, {8, 2});
    const auto root = Root();
    ASSERT_TRUE(
        tree.SelectDestination(root.taskId, {root.controlInstanceId, root.nodeInstanceId, root.pluginInstanceId})
    );
    ASSERT_TRUE(tree.BindScope(root));
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(
        tree.AdmitChild(root, "child", Release(), {"compute.run", PluginOperationKind::kCompute}, now)
    ));
    auto child = root;
    child.taskId = "child";
    child.parentTaskId = "root";
    child.scopeId = "child-scope";
    child.depth = 1;
    child.kind = PluginOperationKind::kCompute;
    ASSERT_TRUE(
        tree.SelectDestination(child.taskId, {child.controlInstanceId, child.nodeInstanceId, child.pluginInstanceId})
    );
    auto invalid = child;
    invalid.scopeId = root.scopeId;
    EXPECT_FALSE(tree.BindScope(invalid));
    invalid = child;
    invalid.controlInstanceId = "other-control-instance";
    EXPECT_FALSE(tree.BindScope(invalid));
    ASSERT_TRUE(tree.BindScope(child));
    EXPECT_EQ(
        std::get<TaskScopeFailure>(
            tree.AdmitChild(child, "grandchild", Release(), {"compute.run", PluginOperationKind::kCompute}, now)
        ),
        TaskScopeFailure::kComputeCannotInvoke
    );
    ASSERT_TRUE(tree.CloseScope(child));
    EXPECT_EQ(tree.CreatedTasks(), 2U);
    EXPECT_EQ(
        std::get<TaskScopeFailure>(
            tree.AdmitChild(root, "second", Release(), {"compute.run", PluginOperationKind::kCompute}, now)
        ),
        TaskScopeFailure::kCapacity
    );
}

TEST(TaskTreeTest, DeadlineDepthAndCancellationCloseAdmissionWithoutErasingScopes)
{
    const auto now = TaskTimePoint{};
    TaskTree tree("root", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, {}, now + 1s, {0, 1024});
    const auto root = Root();
    ASSERT_TRUE(
        tree.SelectDestination(root.taskId, {root.controlInstanceId, root.nodeInstanceId, root.pluginInstanceId})
    );
    ASSERT_TRUE(tree.BindScope(root));
    EXPECT_EQ(
        std::get<TaskScopeFailure>(
            tree.AdmitChild(root, "child", Release(), {"compute.run", PluginOperationKind::kCompute}, now)
        ),
        TaskScopeFailure::kDepth
    );
    EXPECT_EQ(
        std::get<TaskScopeFailure>(
            tree.AdmitChild(root, "child", Release(), {"compute.run", PluginOperationKind::kCompute}, now + 1s)
        ),
        TaskScopeFailure::kDeadline
    );
    tree.Close();
    EXPECT_EQ(tree.OpenScopes(), 1U);
    EXPECT_EQ(
        std::get<TaskScopeFailure>(
            tree.AdmitChild(root, "child", Release(), {"compute.run", PluginOperationKind::kCompute}, now)
        ),
        TaskScopeFailure::kClosed
    );
    EXPECT_TRUE(tree.CloseScope(root));
    EXPECT_FALSE(tree.CloseScope(root));
}

TEST(TaskTreeTest, ScopeCannotChangeAdmittedKindOrSelectedDestination)
{
    const auto now = TaskTimePoint{};
    TaskTree tree("root", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, {}, now + 1s);
    const auto root = Root();
    EXPECT_FALSE(tree.BindScope(root));
    ASSERT_TRUE(
        tree.SelectDestination(root.taskId, {root.controlInstanceId, root.nodeInstanceId, root.pluginInstanceId})
    );
    EXPECT_FALSE(tree.SelectDestination(root.taskId, {"other-control", "other-node", "other-plugin"}));
    auto forged = root;
    forged.kind = PluginOperationKind::kCompute;
    EXPECT_FALSE(tree.BindScope(forged));
    forged = root;
    forged.nodeInstanceId = "other-node";
    EXPECT_FALSE(tree.BindScope(forged));
    forged = root;
    forged.pluginInstanceId = "other-plugin";
    EXPECT_FALSE(tree.BindScope(forged));
    ASSERT_TRUE(tree.BindScope(root));
    EXPECT_FALSE(tree.ValidateCaller(root, now));
    EXPECT_EQ(tree.ValidateCaller(forged, now), TaskScopeFailure::kInvalidCaller);
    EXPECT_EQ(tree.CreatedTasks(), 1U);
}

}  // namespace
}  // namespace dcp::platform

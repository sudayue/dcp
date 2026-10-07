#include <chrono>
#include <string>
#include <utility>
#include <variant>

#include <gtest/gtest.h>

#include "core/task/TaskTree.h"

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
    TaskTree tree("root", Release(), {Release("test.other")}, now + 1s);
    const auto root = Root();
    ASSERT_TRUE(tree.BindScope(root));
    auto admitted = tree.AdmitChild(root, "first", {"test.workflow", {}, {}}, now);
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(admitted));
    EXPECT_EQ(std::get<ChildTaskAdmission>(admitted).target.version, "4.0.0");
    EXPECT_EQ(std::get<ChildTaskAdmission>(admitted).parentTaskId, "root");
    auto changed = Release();
    changed.packageDigest.assign(64, 'b');
    EXPECT_EQ(
        std::get<TaskScopeFailure>(tree.AdmitChild(root, "bad-release", changed, now)),
        TaskScopeFailure::kReleaseMismatch
    );
    EXPECT_EQ(
        std::get<TaskScopeFailure>(tree.AdmitChild(root, "unknown", Release("test.unknown"), now)),
        TaskScopeFailure::kReleaseMismatch
    );
    EXPECT_EQ(tree.CreatedTasks(), 2U);
}

TEST(TaskTreeTest, CompleteBindingPreventsForgedParentAndLateClose)
{
    const auto now = TaskTimePoint{};
    TaskTree tree("root", Release(), {}, now + 1s);
    const auto root = Root();
    ASSERT_TRUE(tree.BindScope(root));
    auto old = root;
    old.pluginInstanceId = "old-plugin-instance";
    EXPECT_FALSE(tree.CloseScope(old));
    EXPECT_EQ(
        std::get<TaskScopeFailure>(tree.AdmitChild(old, "child", Release(), now)), TaskScopeFailure::kInvalidCaller
    );
    EXPECT_EQ(tree.OpenScopes(), 1U);
    EXPECT_TRUE(tree.CloseScope(root));
    EXPECT_EQ(std::get<TaskScopeFailure>(tree.AdmitChild(root, "child", Release(), now)), TaskScopeFailure::kClosed);
    EXPECT_EQ(tree.OpenScopes(), 0U);
}

TEST(TaskTreeTest, FinishedTasksStillCountAndComputeCannotSpawnChildren)
{
    const auto now = TaskTimePoint{};
    TaskTree tree("root", Release(), {}, now + 1s, {8, 2});
    const auto root = Root();
    ASSERT_TRUE(tree.BindScope(root));
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(tree.AdmitChild(root, "child", Release(), now)));
    auto child = root;
    child.taskId = "child";
    child.parentTaskId = "root";
    child.scopeId = "child-scope";
    child.depth = 1;
    child.kind = PluginOperationKind::kCompute;
    auto invalid = child;
    invalid.scopeId = root.scopeId;
    EXPECT_FALSE(tree.BindScope(invalid));
    invalid = child;
    invalid.controlInstanceId = "other-control-instance";
    EXPECT_FALSE(tree.BindScope(invalid));
    ASSERT_TRUE(tree.BindScope(child));
    EXPECT_EQ(
        std::get<TaskScopeFailure>(tree.AdmitChild(child, "grandchild", Release(), now)),
        TaskScopeFailure::kComputeCannotInvoke
    );
    ASSERT_TRUE(tree.CloseScope(child));
    EXPECT_EQ(tree.CreatedTasks(), 2U);
    EXPECT_EQ(std::get<TaskScopeFailure>(tree.AdmitChild(root, "second", Release(), now)), TaskScopeFailure::kCapacity);
}

TEST(TaskTreeTest, DeadlineDepthAndCancellationCloseAdmissionWithoutErasingScopes)
{
    const auto now = TaskTimePoint{};
    TaskTree tree("root", Release(), {}, now + 1s, {0, 1024});
    const auto root = Root();
    ASSERT_TRUE(tree.BindScope(root));
    EXPECT_EQ(std::get<TaskScopeFailure>(tree.AdmitChild(root, "child", Release(), now)), TaskScopeFailure::kDepth);
    EXPECT_EQ(
        std::get<TaskScopeFailure>(tree.AdmitChild(root, "child", Release(), now + 1s)), TaskScopeFailure::kDeadline
    );
    tree.Close();
    EXPECT_EQ(tree.OpenScopes(), 1U);
    EXPECT_EQ(std::get<TaskScopeFailure>(tree.AdmitChild(root, "child", Release(), now)), TaskScopeFailure::kClosed);
    EXPECT_TRUE(tree.CloseScope(root));
    EXPECT_FALSE(tree.CloseScope(root));
}

}  // namespace
}  // namespace dcp::platform

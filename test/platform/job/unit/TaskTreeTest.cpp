#include <chrono>
#include <memory>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/ValueFormat.h"
#include "job/TaskTree.h"

namespace dcp::platform {
namespace {
using namespace std::chrono_literals;
dcp::PluginRelease Release(std::string pluginId = "test.workflow")
{
    return {std::move(pluginId), "4.0.0", std::string(64, 'a')};
}
TaskDestination Destination()
{
    return {"control", "node", "plugin"};
}
std::shared_ptr<const PluginReleaseSnapshot> Snapshot()
{
    return std::make_shared<const PluginReleaseSnapshot>(PluginReleaseSnapshot{{Release().pluginId, Release()}});
}
constexpr TaskTimePoint kNow{};
TEST(TaskTreeTest, FrozenReleaseAndStableNodesSurviveInsertion)
{
    TaskTree tree(
        {"root", "root-request", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, Snapshot()
    );
    ASSERT_TRUE(tree.BindExecution("root", Destination()));
    const auto root = tree.Find("root");
    ASSERT_NE(root, tree.End());
    for (int index = 0; index < 100; ++index) {
        const auto id = "child-" + std::to_string(index);
        const auto admitted = tree.AdmitChild(
            {"root", id, id, Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 2s}, kNow
        );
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
        std::get<TaskAdmissionFailure>(tree.AdmitChild(
            {"root",
             "unknown",
             "request",
             Release("test.unknown"),
             {"compute.run", PluginOperationKind::kCompute},
             kNow + 1s},
            kNow
        )),
        TaskAdmissionFailure::kReleaseMismatch
    );
    auto changed = Release();
    changed.packageDigest.assign(64, 'b');
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(tree.AdmitChild(
            {"root", "bad", "request", changed, {"compute.run", PluginOperationKind::kCompute}, kNow + 1s}, kNow
        )),
        TaskAdmissionFailure::kReleaseMismatch
    );
}
TEST(TaskTreeTest, OneBindingAndExactExecutionContract)
{
    const TaskOperation operation{"workflow.run", PluginOperationKind::kWorkflow};
    TaskTree tree({"root", "root-request", Release(), operation, kNow + 1s}, Snapshot());
    EXPECT_EQ(tree.ValidateCaller("root", kNow), TaskAdmissionFailure::kInvalidCaller);
    EXPECT_FALSE(tree.BindExecution("unknown", Destination()));
    EXPECT_FALSE(tree.BindExecution("root", {"", "node", "plugin"}));
    ASSERT_TRUE(tree.BindExecution("root", Destination()));
    EXPECT_FALSE(tree.BindExecution("root", {"control", "other-node", "other-plugin"}));
    EXPECT_FALSE(tree.ValidateExecution("root", Release(), operation, kNow));
    EXPECT_EQ(
        tree.ValidateExecution("root", Release(), {"other", operation.kind}, kNow),
        TaskAdmissionFailure::kReleaseMismatch
    );
    EXPECT_EQ(
        tree.ValidateExecution("root", Release(), {operation.name, PluginOperationKind::kCompute}, kNow),
        TaskAdmissionFailure::kReleaseMismatch
    );
    EXPECT_EQ(
        tree.ValidateExecution("root", {"test.workflow", {}, {}}, operation, kNow),
        TaskAdmissionFailure::kReleaseMismatch
    );
    EXPECT_FALSE(tree.CloseTask("unknown"));
    ASSERT_TRUE(tree.CloseTask("root"));
    EXPECT_FALSE(tree.CloseTask("root"));
    EXPECT_EQ(tree.ValidateCaller("root", kNow), TaskAdmissionFailure::kClosed);
    EXPECT_EQ(tree.OpenTasks(), 0U);
    EXPECT_NE(tree.Find("root"), tree.End());
}

TEST(TaskTreeTest, DiscardUnboundLeafRestoresCapacityWithoutRemovingBoundTasks)
{
    TaskTree tree(
        {"root", "root-request", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, Snapshot(),
        {8, 2}
    );
    ASSERT_TRUE(tree.BindExecution("root", Destination()));
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(tree.AdmitChild(
        {"root", "pending", "request", Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 1s}, kNow
    )));
    EXPECT_FALSE(tree.DiscardUnboundTask("root"));
    EXPECT_TRUE(tree.DiscardUnboundTask("pending"));
    EXPECT_EQ(tree.CreatedTasks(), 1U);
    EXPECT_EQ(tree.Find("pending"), tree.End());
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(tree.AdmitChild(
        {"root", "bound", "request", Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 1s}, kNow
    )));
    ASSERT_TRUE(tree.BindExecution("bound", Destination()));
    EXPECT_FALSE(tree.DiscardUnboundTask("bound"));
    EXPECT_EQ(tree.Subtree("root").size(), 2U);
}
TEST(TaskTreeTest, FinishedNodesStillCountAndComputeCannotSpawn)
{
    TaskTree tree(
        {"root", "root-request", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, Snapshot(),
        {8, 2}
    );
    ASSERT_TRUE(tree.BindExecution("root", Destination()));
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(tree.AdmitChild(
        {"root", "child", "request", Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 1s}, kNow
    )));
    EXPECT_FALSE(tree.BindExecution("child", {"other-control", "node", "plugin"}));
    ASSERT_TRUE(tree.BindExecution("child", Destination()));
    EXPECT_EQ(tree.ValidateCaller("child", kNow), TaskAdmissionFailure::kComputeCannotInvoke);
    ASSERT_TRUE(tree.CloseTask("child"));
    EXPECT_EQ(tree.CreatedTasks(), 2U);
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(tree.AdmitChild(
            {"root", "second", "request2", Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 1s}, kNow
        )),
        TaskAdmissionFailure::kCapacity
    );
}
TEST(TaskTreeTest, DeadlineDepthDuplicateAndCloseDoNotPartiallyAdmit)
{
    TaskTree tree(
        {"root", "root-request", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, Snapshot(),
        {1, 1024}
    );
    ASSERT_TRUE(tree.BindExecution("root", Destination()));
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(tree.AdmitChild(
        {"root", "child", "request", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 500ms}, kNow
    )));
    ASSERT_TRUE(tree.BindExecution("child", Destination()));
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(tree.AdmitChild(
            {"child", "grandchild", "request", Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 1s},
            kNow
        )),
        TaskAdmissionFailure::kDepth
    );
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(tree.AdmitChild(
            {"root", "child", "again", Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 1s}, kNow
        )),
        TaskAdmissionFailure::kDuplicateTask
    );
    EXPECT_EQ(tree.ValidateCaller("child", kNow + 500ms), TaskAdmissionFailure::kDeadline);
    EXPECT_EQ(tree.ValidateCaller("root", kNow + 1s), TaskAdmissionFailure::kDeadline);
    EXPECT_EQ(tree.CreatedTasks(), 2U);
    tree.Close();
    EXPECT_EQ(tree.OpenTasks(), 2U);
    EXPECT_EQ(tree.ValidateCaller("root", kNow), TaskAdmissionFailure::kClosed);
    EXPECT_TRUE(tree.CloseTask("child"));
}
TEST(TaskTreeTest, CancellationTraversesOnlyMatchingSubtreesAndPreventsLaterAdmission)
{
    TaskTree tree(
        {"root", "root-request", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, Snapshot()
    );
    ASSERT_TRUE(tree.BindExecution("root", Destination()));
    for (const auto& id : {"branch", "sibling"}) {
        ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(tree.AdmitChild(
            {"root", id, id, Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, kNow
        )));
        ASSERT_TRUE(tree.BindExecution(id, Destination()));
    }
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(tree.AdmitChild(
        {"branch", "leaf", "leaf-request", Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 1s}, kNow
    )));
    ASSERT_TRUE(tree.BindExecution("leaf", Destination()));
    ASSERT_TRUE(tree.CloseTask("leaf"));
    auto cancelled = tree.CancelChildCalls("root", "branch", kNow);
    ASSERT_TRUE(std::holds_alternative<std::vector<std::string>>(cancelled));
    EXPECT_EQ(std::get<std::vector<std::string>>(cancelled), (std::vector<std::string>{"branch", "leaf"}));
    EXPECT_FALSE(tree.ValidateCaller("sibling", kNow));
    EXPECT_EQ(tree.ValidateCaller("branch", kNow), TaskAdmissionFailure::kInvalidCaller);
    EXPECT_EQ(tree.CreatedTasks(), 4U);
    EXPECT_TRUE(std::holds_alternative<std::vector<std::string>>(tree.CancelChildCalls("root", "future", kNow)));
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(tree.AdmitChild(
            {"root", "new", "future", Release(), {"compute.run", PluginOperationKind::kCompute}, kNow + 1s}, kNow
        )),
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
    childRelease.packageDigest.assign(64, 'b');
    releases->emplace(childRelease.pluginId, childRelease);
    const std::shared_ptr<const PluginReleaseSnapshot> snapshot = releases;
    TaskTree tree(
        {"root", "root-request", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, snapshot
    );
    ASSERT_TRUE(tree.BindExecution("root", Destination()));
    const auto admitted = tree.AdmitChild(
        {"root", "child", "request", childRelease, {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, kNow
    );
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(admitted));
    EXPECT_EQ(std::get<ChildTaskAdmission>(admitted).target, childRelease);
    ASSERT_TRUE(tree.BindExecution("child", Destination()));
    const auto grandchild = tree.AdmitChild(
        {"child",
         "grandchild",
         "grandchild-request",
         childRelease,
         {"compute.run", PluginOperationKind::kCompute},
         kNow + 1s},
        kNow
    );
    ASSERT_TRUE(std::holds_alternative<ChildTaskAdmission>(grandchild));
    EXPECT_EQ(std::get<ChildTaskAdmission>(grandchild).target, childRelease);
    auto changed = childRelease;
    changed.version = "6.0.0";
    EXPECT_EQ(
        std::get<TaskAdmissionFailure>(tree.AdmitChild(
            {"root", "changed", "changed-request", changed, {"compute.run", PluginOperationKind::kCompute}, kNow + 1s},
            kNow
        )),
        TaskAdmissionFailure::kReleaseMismatch
    );
}
TEST(TaskTreeTest, InvalidRequestIdsCannotOccupyCancellationCapacityOrAdmitChildren)
{
    TaskTree tree(
        {"root", "root-request", Release(), {"workflow.run", PluginOperationKind::kWorkflow}, kNow + 1s}, Snapshot()
    );
    ASSERT_TRUE(tree.BindExecution("root", Destination()));
    const std::vector<std::string> invalidIds{
        "", std::string(129, 'a'), "has space", "line\nbreak", std::string("a\0b", 3), "非ASCII"
    };
    for (const auto& id : invalidIds) {
        EXPECT_FALSE(IsValidRequestId(id));
        EXPECT_EQ(tree.ValidateChildCall("root", id, kNow), TaskAdmissionFailure::kInvalidCaller);
        EXPECT_EQ(
            std::get<TaskAdmissionFailure>(tree.CancelChildCalls("root", id, kNow)),
            TaskAdmissionFailure::kInvalidCaller
        );
    }
    for (int index = 0; index < 1024; ++index) {
        const auto invalid = "\n" + std::to_string(index);
        EXPECT_TRUE(std::holds_alternative<TaskAdmissionFailure>(tree.CancelChildCalls("root", invalid, kNow)));
    }
    const std::string valid(128, '~');
    EXPECT_TRUE(IsValidRequestId(valid));
    EXPECT_TRUE(std::holds_alternative<std::vector<std::string>>(tree.CancelChildCalls("root", valid, kNow)));
    EXPECT_TRUE(std::holds_alternative<std::vector<std::string>>(tree.CancelChildCalls("root", valid, kNow)));
    EXPECT_EQ(tree.ValidateChildCall("root", valid, kNow), TaskAdmissionFailure::kCancelled);
    EXPECT_FALSE(tree.ValidateChildCall("root", "!request-1", kNow));
}
}  // namespace
}  // namespace dcp::platform

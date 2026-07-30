#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <unordered_set>

#include <gtest/gtest.h>

#include "Worker/WorkerDirectory.h"

namespace dcp {
namespace {

WorkerPluginSnapshot MakeRouteSnapshot(const std::string& endpoint, const std::string& instanceId,
                                       std::uint64_t revision, const std::string& routeKey,
                                       std::uint32_t activeTasks = 0, std::uint32_t maxTasks = 4)
{
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = endpoint;
    snapshot.workerInstanceId = instanceId;
    snapshot.revision = revision;
    snapshot.supportedRouteKeys.push_back(routeKey);
    snapshot.activeTasks = activeTasks;
    snapshot.maxTasks = maxTasks;
    return snapshot;
}

TEST(WorkerDirectoryTest, RegisterWorkerReportsIdempotenceAndReplacedSession)
{
    WorkerDirectory directory;

    const WorkerRegisterResult first = directory.RegisterWorker("worker-a", "instance-a");
    EXPECT_TRUE(first.accepted);
    EXPECT_FALSE(first.replacedSession.has_value());

    const WorkerRegisterResult duplicate = directory.RegisterWorker("worker-a", "instance-a");
    EXPECT_TRUE(duplicate.accepted);
    EXPECT_FALSE(duplicate.replacedSession.has_value());

    const WorkerRegisterResult replacement = directory.RegisterWorker("worker-a", "instance-b");
    ASSERT_TRUE(replacement.accepted);
    ASSERT_TRUE(replacement.replacedSession.has_value());
    EXPECT_EQ("worker-a", replacement.replacedSession->endpoint);
    EXPECT_EQ("instance-a", replacement.replacedSession->instanceId);
}

TEST(WorkerDirectoryTest, FirstSnapshotRejectsMissingWorkerSession)
{
    WorkerDirectory directory;

    const SnapshotApplyResult result =
        directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1"));

    EXPECT_EQ(SnapshotApplyStatus::kUnregistered, result.status);
    EXPECT_FALSE(directory.HasWorker("worker-a"));
}

TEST(WorkerDirectoryTest, RecoveryRegistrationNeverReplacesConcurrentInstance)
{
    WorkerDirectory directory;
    ASSERT_TRUE(directory.RegisterWorker("worker-a", "instance-b").accepted);

    const WorkerRegisterResult recovery =
        directory.RegisterWorker("worker-a", "instance-a", WorkerRegisterMode::kOnlyIfAbsent);

    EXPECT_FALSE(recovery.accepted);
    EXPECT_EQ(WorkerRegisterStatus::kEndpointOccupied, recovery.status);
    EXPECT_FALSE(directory.IsWorkerAvailable("worker-a", "instance-a"));
    EXPECT_TRUE(directory.HasWorker("worker-a"));
}

TEST(WorkerDirectoryTest, RegisteredWorkerUsesFirstSnapshotGracePeriod)
{
    auto now = std::chrono::steady_clock::time_point{};
    WorkerDirectoryOptions options;
    options.snapshotTtl = std::chrono::seconds(10);
    options.firstSnapshotGracePeriod = std::chrono::seconds(5);
    options.clockNow = [&now]() { return now; };
    WorkerDirectory directory(options);
    ASSERT_TRUE(directory.RegisterWorker("worker-a", "instance-a").accepted);

    now += std::chrono::seconds(5);
    EXPECT_TRUE(directory.RemoveExpiredWorkers().empty());
    EXPECT_TRUE(directory.HasWorker("worker-a"));

    now += std::chrono::milliseconds(1);
    const std::vector<WorkerSession> expired = directory.RemoveExpiredWorkers();
    ASSERT_EQ(1U, expired.size());
    EXPECT_EQ("instance-a", expired.front().instanceId);
    EXPECT_FALSE(directory.HasWorker("worker-a"));
}

TEST(WorkerDirectoryTest, AcceptedSnapshotUsesSnapshotTtlAndRemovesRouteState)
{
    auto now = std::chrono::steady_clock::time_point{};
    WorkerDirectoryOptions options;
    options.snapshotTtl = std::chrono::seconds(10);
    options.firstSnapshotGracePeriod = std::chrono::seconds(5);
    options.clockNow = [&now]() { return now; };
    WorkerDirectory directory(options);
    ASSERT_TRUE(directory.RegisterWorker("worker-a", "instance-a").accepted);
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).IsAccepted());

    now += std::chrono::seconds(10) + std::chrono::milliseconds(1);
    ASSERT_EQ(1U, directory.RemoveExpiredWorkers().size());

    EXPECT_FALSE(directory.HasWorker("worker-a"));
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/1").status);
}

TEST(WorkerDirectoryTest, InfiniteSnapshotTtlSkipsAllExpiration)
{
    auto now = std::chrono::steady_clock::time_point{};
    WorkerDirectoryOptions options;
    options.snapshotTtl = std::chrono::milliseconds::max();
    options.firstSnapshotGracePeriod = std::chrono::milliseconds(1);
    options.clockNow = [&now]() { return now; };
    WorkerDirectory directory(options);
    ASSERT_TRUE(directory.RegisterWorker("standalone-local", "standalone-instance").accepted);

    now += std::chrono::hours(24);

    EXPECT_TRUE(directory.RemoveExpiredWorkers().empty());
    EXPECT_TRUE(directory.HasWorker("standalone-local"));
}

TEST(WorkerDirectoryTest, ApplySnapshotAppliesFirstAndDuplicatesSameRevision)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    const auto snapshot = MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1");

    EXPECT_EQ(SnapshotApplyStatus::kApplied, directory.ApplySnapshot(snapshot).status);
    EXPECT_EQ(SnapshotApplyStatus::kDuplicate, directory.ApplySnapshot(snapshot).status);
    const WorkerRouteSelectionResult selection = directory.SelectRouteForTask("model/1");
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, selection.status);
    ASSERT_TRUE(selection.target.has_value());
}

TEST(WorkerDirectoryTest, StaleSnapshotDoesNotRollbackState)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");

    EXPECT_EQ(SnapshotApplyStatus::kApplied,
              directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 2, "model/new")).status);
    EXPECT_EQ(SnapshotApplyStatus::kStale,
              directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/old")).status);

    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, directory.SelectRouteForTask("model/new").status);
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/old").status);
}

TEST(WorkerDirectoryTest, SameRevisionDifferentContentIsConflict)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    EXPECT_EQ(SnapshotApplyStatus::kApplied,
              directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).status);
    EXPECT_EQ(SnapshotApplyStatus::kConflict,
              directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/2")).status);
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, directory.SelectRouteForTask("model/1").status);
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/2").status);
}

TEST(WorkerDirectoryTest, PluginDirectoryFieldsParticipateInSnapshotAndViews)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    auto snapshot = MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7");
    dcp::v1::PluginInstanceSnapshot modelPlugin;
    modelPlugin.set_route_key("model/7");
    modelPlugin.set_model_info_json(R"({"name":"demo"})");
    auto* descriptor = modelPlugin.mutable_plugin_descriptor();
    descriptor->set_plugin_id(7);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor->mutable_model()->set_algorithm("predict");
    snapshot.plugins.push_back(modelPlugin);
    ASSERT_TRUE(directory.ApplySnapshot(snapshot).IsAccepted());

    const auto models = directory.ListModels();
    ASSERT_EQ(1U, models.size());
    EXPECT_EQ(7, models.front().pluginId);
    EXPECT_EQ("model/7", models.front().routeKey);
    EXPECT_EQ(R"({"name":"demo"})", models.front().modelInfoJson);
    const auto algorithms = directory.ListAlgorithms();
    ASSERT_EQ(1U, algorithms.size());
    EXPECT_EQ("predict", algorithms.front().name);
    EXPECT_EQ(1, algorithms.front().workerCount);

    snapshot.plugins.front().set_model_info_json(R"({"name":"changed"})");
    EXPECT_EQ(SnapshotApplyStatus::kConflict, directory.ApplySnapshot(snapshot).status);
}

TEST(WorkerDirectoryTest, RejectsMismatchedPluginDescriptorDetail)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    auto snapshot = MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7");
    auto& plugin = snapshot.plugins.emplace_back();
    plugin.set_route_key("model/7");
    plugin.set_model_info_json("{}");
    auto* descriptor = plugin.mutable_plugin_descriptor();
    descriptor->set_plugin_id(7);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor->mutable_host()->add_capabilities("predict");

    EXPECT_EQ(SnapshotApplyStatus::kInvalid, directory.ApplySnapshot(snapshot).status);
}

TEST(WorkerDirectoryTest, RejectsDescriptorWhoseCanonicalRouteDoesNotMatchSnapshot)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    auto snapshot = MakeRouteSnapshot("worker-a", "instance-a", 1, "model/8");
    auto& plugin = snapshot.plugins.emplace_back();
    plugin.set_route_key("model/8");
    plugin.set_model_info_json("{}");
    auto* descriptor = plugin.mutable_plugin_descriptor();
    descriptor->set_plugin_id(7);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor->mutable_model()->set_algorithm("predict");

    EXPECT_EQ(SnapshotApplyStatus::kInvalid, directory.ApplySnapshot(snapshot).status);
}

TEST(WorkerDirectoryTest, RejectsHostSnapshotWithModelPresentationData)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    auto snapshot = MakeRouteSnapshot("worker-a", "instance-a", 1, "host/1001");
    auto& plugin = snapshot.plugins.emplace_back();
    plugin.set_route_key("host/1001");
    plugin.set_model_info_json("{}");
    auto* descriptor = plugin.mutable_plugin_descriptor();
    descriptor->set_plugin_id(1001);
    descriptor->set_type(dcp::v1::PLUGIN_TYPE_HOST);
    descriptor->mutable_host()->add_capabilities("calculate");

    EXPECT_EQ(SnapshotApplyStatus::kInvalid, directory.ApplySnapshot(snapshot).status);
}

TEST(WorkerDirectoryTest, NewWorkerInstanceCanRestartRevisionFromOne)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-old");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-old", 9, "model/old")).IsAccepted());

    directory.RegisterWorker("worker-a", "instance-new");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-new", 1, "model/new")).IsAccepted());

    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/old").status);
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, directory.SelectRouteForTask("model/new").status);
}

TEST(WorkerDirectoryTest, SnapshotRouteChangeRemovesOldRouteFromSelection)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/old")).IsAccepted());

    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 2, "model/new")).IsAccepted());

    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/old").status);
    const WorkerRouteSelectionResult selected = directory.SelectRouteForTask("model/new");
    ASSERT_TRUE(selected.target.has_value());
    EXPECT_EQ("worker-a", selected.target->endpoint);
}

TEST(WorkerDirectoryTest, ApplySnapshotReportsInstanceMismatch)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    EXPECT_EQ(SnapshotApplyStatus::kInstanceMismatch,
              directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-other", 1, "model/1")).status);
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/1").status);
}

TEST(WorkerDirectoryTest, ApplySnapshotRejectsInvalidRouteKey)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    auto snapshot = MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1");
    snapshot.supportedRouteKeys.front() = "invalid//route";

    EXPECT_EQ(SnapshotApplyStatus::kInvalid, directory.ApplySnapshot(snapshot).status);
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("invalid//route").status);
}

TEST(WorkerDirectoryTest, ApplySnapshotRejectsBadTaskCounts)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    EXPECT_EQ(SnapshotApplyStatus::kInvalid,
              directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1", 0, 0)).status);
    EXPECT_EQ(SnapshotApplyStatus::kInvalid,
              directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1", 8, 4)).status);
}

TEST(WorkerDirectoryTest, SelectRouteHonorsRouteKeyAndExclusion)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-x", "instance-x");
    directory.RegisterWorker("worker-y", "instance-y");
    directory.RegisterWorker("worker-x2", "instance-x2");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-x", "instance-x", 1, "route-x")).IsAccepted());
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-y", "instance-y", 1, "route-y")).IsAccepted());
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-x2", "instance-x2", 1, "route-x")).IsAccepted());

    const WorkerRouteSelectionResult first = directory.SelectRouteForTask("route-x");
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, first.status);
    ASSERT_TRUE(first.target.has_value());
    EXPECT_NE("worker-y", first.target->endpoint);

    const std::unordered_set<std::string> excluded{first.target->endpoint};
    const WorkerRouteSelectionResult second = directory.SelectRouteForTask("route-x", excluded);
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, second.status);
    ASSERT_TRUE(second.target.has_value());
    EXPECT_NE(first.target->endpoint, second.target->endpoint);
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, directory.SelectRouteForTask("route-y", {"worker-y"}).status);
}

TEST(WorkerDirectoryTest, SelectRouteRoundRobinsAmongEqualLoadWorkers)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-x", "instance-x");
    directory.RegisterWorker("worker-y", "instance-y");
    directory.RegisterWorker("worker-x2", "instance-x2");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-x", "instance-x", 1, "route-x")).IsAccepted());
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-y", "instance-y", 1, "route-y")).IsAccepted());
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-x2", "instance-x2", 1, "route-x")).IsAccepted());

    std::unordered_set<std::string> seen;
    for (int requestIndex = 0; requestIndex < 100; ++requestIndex) {
        const WorkerRouteSelectionResult selection = directory.SelectRouteForTask("route-x");
        EXPECT_EQ(WorkerRouteSelectionStatus::kReady, selection.status);
        ASSERT_TRUE(selection.target.has_value());
        EXPECT_NE("worker-y", selection.target->endpoint);
        seen.insert(selection.target->endpoint);
    }
    EXPECT_EQ(2U, seen.size());
}

TEST(WorkerDirectoryTest, SelectRouteForTaskDistinguishesNotFoundFromUnavailable)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1", 4, 4)).IsAccepted());

    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/2").status);
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, directory.SelectRouteForTask("model/1").status);

    directory.RegisterWorker("worker-b", "instance-b");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-b", "instance-b", 1, "model/1", 0, 4)).IsAccepted());
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, directory.SelectRouteForTask("model/1").status);
    // 排除就绪 worker 后仅剩满载 worker：路由仍存在，回退为 kUnavailable 而非 kNotFound。
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, directory.SelectRouteForTask("model/1", {"worker-b"}).status);
}

TEST(WorkerDirectoryTest, ExpiredSnapshotIsNotSelectable)
{
    WorkerDirectory directory(std::chrono::milliseconds(10));
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).IsAccepted());

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/1").status);
    EXPECT_FALSE(directory.IsWorkerAvailable("worker-a", "instance-a"));
}

TEST(WorkerDirectoryTest, VeryLargeSnapshotTtlDoesNotOverflow)
{
    WorkerDirectory directory(std::chrono::milliseconds::max() - std::chrono::milliseconds(1));
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).IsAccepted());

    std::this_thread::sleep_for(std::chrono::milliseconds(1));

    EXPECT_TRUE(directory.IsWorkerAvailable("worker-a", "instance-a"));
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, directory.SelectRouteForTask("model/1").status);
}

TEST(WorkerDirectoryTest, NonPositiveSnapshotTtlExpiresImmediatelyWithoutOverflow)
{
    WorkerDirectory directory(std::chrono::milliseconds::min());
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).IsAccepted());

    EXPECT_FALSE(directory.IsWorkerAvailable("worker-a", "instance-a"));
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/1").status);
}

TEST(WorkerDirectoryTest, ZeroSnapshotTtlExpiresOnlyAfterClockAdvances)
{
    auto now = std::chrono::steady_clock::time_point{};
    WorkerDirectoryOptions options;
    options.snapshotTtl = std::chrono::milliseconds::zero();
    options.firstSnapshotGracePeriod = std::chrono::milliseconds::zero();
    options.clockNow = [&now]() { return now; };
    WorkerDirectory directory(options);
    directory.RegisterWorker("worker-a", "instance-a");
    EXPECT_TRUE(directory.RemoveExpiredWorkers().empty());
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).IsAccepted());
    EXPECT_TRUE(directory.RemoveExpiredWorkers().empty());

    now += std::chrono::milliseconds(1);

    EXPECT_EQ(1U, directory.RemoveExpiredWorkers().size());
}

TEST(WorkerDirectoryTest, SelectRouteExcludesFullWorkerAndDuplicateRefreshesFreshness)
{
    WorkerDirectory directory(std::chrono::milliseconds(30));
    directory.RegisterWorker("worker-full", "instance-full");
    directory.RegisterWorker("worker-ready", "instance-ready");
    auto fullSnapshot = MakeRouteSnapshot("worker-full", "instance-full", 1, "model/1", 4, 4);
    const auto readySnapshot = MakeRouteSnapshot("worker-ready", "instance-ready", 1, "model/1", 0, 4);
    ASSERT_TRUE(directory.ApplySnapshot(fullSnapshot).IsAccepted());
    ASSERT_TRUE(directory.ApplySnapshot(readySnapshot).IsAccepted());

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(SnapshotApplyStatus::kDuplicate, directory.ApplySnapshot(readySnapshot).status);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    const WorkerRouteSelectionResult selected = directory.SelectRouteForTask("model/1");
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, selected.status);
    ASSERT_TRUE(selected.target.has_value());
    EXPECT_EQ("worker-ready", selected.target->endpoint);
}

TEST(WorkerDirectoryTest, IsWorkerAvailableReflectsRegistrationAndFreshness)
{
    WorkerDirectory directory(std::chrono::milliseconds(30));
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).IsAccepted());
    EXPECT_TRUE(directory.IsWorkerAvailable("worker-a", "instance-a"));
    EXPECT_FALSE(directory.IsWorkerAvailable("worker-a", "instance-other"));
    EXPECT_FALSE(directory.IsWorkerAvailable("worker-b", "instance-b"));
    EXPECT_EQ(1U, directory.WorkerCount());
    EXPECT_TRUE(directory.HasWorker("worker-a"));
}

TEST(WorkerDirectoryTest, UnregisterWorkerRemovesWorker)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).IsAccepted());

    EXPECT_FALSE(directory.UnregisterWorker("worker-a", "instance-other"));
    EXPECT_TRUE(directory.UnregisterWorker("worker-a", "instance-a"));
    EXPECT_FALSE(directory.HasWorker("worker-a"));
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, directory.SelectRouteForTask("model/1").status);
}

TEST(WorkerDirectoryTest, UnregisterWorkerRejectsEmptyInstanceId)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/1")).IsAccepted());

    EXPECT_FALSE(directory.UnregisterWorker("worker-a", ""));
    EXPECT_TRUE(directory.HasWorker("worker-a"));
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, directory.SelectRouteForTask("model/1").status);
}

}  // namespace
}  // namespace dcp

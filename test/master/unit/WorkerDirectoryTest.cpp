#include <chrono>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>

#include <gtest/gtest.h>

#include "Scheduler/WorkerDirectory.h"

namespace dcp {
namespace {

dcp::v1::PluginInfo MakePlugin(const std::string& pluginId, int catalogId, const std::string& algorithm,
                               const std::string& pluginType = "model")
{
    dcp::v1::PluginInfo plugin;
    plugin.set_plugin_id(pluginId);
    plugin.set_catalog_id(catalogId);
    plugin.set_plugin_type(pluginType);
    if (pluginType == "model") {
        plugin.set_model_info("{}");
    }
    plugin.add_algorithms(algorithm);
    return plugin;
}

WorkerPluginSnapshot MakeSnapshot(const std::string& endpoint, const std::string& instanceId, std::uint64_t revision,
                                  const dcp::v1::PluginInfo& plugin)
{
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = endpoint;
    snapshot.workerInstanceId = instanceId;
    snapshot.revision = revision;
    snapshot.supportedRouteKeys.push_back(plugin.plugin_id());
    snapshot.maxTasks = 4;
    snapshot.compatibilityPlugins.push_back(plugin);
    dcp::v1::LegacyPluginRoute legacyRoute;
    legacyRoute.set_plugin_id(plugin.plugin_id());
    legacyRoute.set_route_key(plugin.plugin_id());
    snapshot.legacyPluginRoutes.push_back(std::move(legacyRoute));
    return snapshot;
}

TEST(WorkerDirectoryTest, StaleAndDuplicateSnapshotsDoNotRollbackState)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");

    const auto revisionTwo = MakeSnapshot("worker-a", "instance-a", 2, MakePlugin("plugin-new", 2, "new"));
    EXPECT_EQ(SnapshotApplyStatus::kApplied, directory.ApplySnapshot(revisionTwo).status);
    EXPECT_EQ(SnapshotApplyStatus::kDuplicate, directory.ApplySnapshot(revisionTwo).status);

    const auto revisionOne = MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-old", 1, "old"));
    EXPECT_EQ(SnapshotApplyStatus::kStale, directory.ApplySnapshot(revisionOne).status);
    EXPECT_TRUE(directory.Select("plugin-new").has_value());
    EXPECT_FALSE(directory.Select("plugin-old").has_value());
}

TEST(WorkerDirectoryTest, NewWorkerInstanceCanRestartRevisionFromOne)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-old");
    ASSERT_TRUE(directory.ApplySnapshot(MakeSnapshot("worker-a", "instance-old", 9, MakePlugin("plugin-old", 1, "old")))
                    .IsAccepted());

    directory.RegisterWorker("worker-a", "instance-new");
    ASSERT_TRUE(directory.ApplySnapshot(MakeSnapshot("worker-a", "instance-new", 1, MakePlugin("plugin-new", 2, "new")))
                    .IsAccepted());

    EXPECT_FALSE(directory.Select("plugin-old").has_value());
    EXPECT_TRUE(directory.Select("plugin-new").has_value());
}

TEST(WorkerDirectoryTest, SelectsOnlyWorkersThatAdvertisePluginAndHonorsExclusion)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-x", "instance-x");
    directory.RegisterWorker("worker-y", "instance-y");
    directory.RegisterWorker("worker-x2", "instance-x2");
    ASSERT_TRUE(directory.ApplySnapshot(MakeSnapshot("worker-x", "instance-x", 1, MakePlugin("plugin-x", 1, "x")))
                    .IsAccepted());
    ASSERT_TRUE(directory.ApplySnapshot(MakeSnapshot("worker-y", "instance-y", 1, MakePlugin("plugin-y", 2, "y")))
                    .IsAccepted());
    ASSERT_TRUE(directory.ApplySnapshot(MakeSnapshot("worker-x2", "instance-x2", 1, MakePlugin("plugin-x", 1, "x")))
                    .IsAccepted());

    const auto first = directory.Select("plugin-x");
    ASSERT_TRUE(first.has_value());
    EXPECT_NE("worker-y", first->endpoint);

    const std::unordered_set<std::string> excluded{first->endpoint};
    const auto second = directory.Select("plugin-x", excluded);
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->endpoint, second->endpoint);
    EXPECT_FALSE(directory.Select("plugin-y", {"worker-y"}).has_value());

    for (int requestIndex = 0; requestIndex < 100; ++requestIndex) {
        const auto target = directory.Select("plugin-x");
        ASSERT_TRUE(target.has_value());
        EXPECT_NE("worker-y", target->endpoint);
    }
}

TEST(WorkerDirectoryTest, CatalogConflictIsReportedAndRejectedAtomically)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    directory.RegisterWorker("worker-b", "instance-b");
    ASSERT_TRUE(directory.ApplySnapshot(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 7, "a")))
                    .IsAccepted());

    const auto conflict =
        directory.ApplySnapshot(MakeSnapshot("worker-b", "instance-b", 1, MakePlugin("plugin-b", 7, "b")));
    EXPECT_EQ(SnapshotApplyStatus::kConflict, conflict.status);
    EXPECT_FALSE(directory.Select("plugin-b").has_value());
    EXPECT_EQ(ModelLookupStatus::kResolved, directory.ResolveModel(7).status);
    EXPECT_EQ("plugin-a", directory.ResolveModel(7).pluginId);
}

TEST(WorkerDirectoryTest, HostPluginIsExcludedFromModelIndex)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(
        directory.ApplySnapshot(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("host-a", -1, "a", "host")))
            .IsAccepted());

    EXPECT_EQ(ModelLookupStatus::kNotFound, directory.ResolveModel(7).status);
    EXPECT_TRUE(directory.ListModels().empty());
    ASSERT_EQ(directory.ListAlgorithms().size(), 1U);
    EXPECT_EQ(directory.ListAlgorithms().front().name, "a");
}

TEST(WorkerDirectoryTest, HostPluginCannotDeclareModelIdInSnapshot)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    const auto invalidSnapshot = MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("host-a", 7, "a", "host"));

    EXPECT_EQ(SnapshotApplyStatus::kInvalid, directory.ApplySnapshot(invalidSnapshot).status);
    EXPECT_FALSE(directory.Select("host-a").has_value());
}

TEST(WorkerDirectoryTest, SameModelCanBeAdvertisedByMultipleWorkers)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    directory.RegisterWorker("worker-b", "instance-b");
    ASSERT_TRUE(
        directory.ApplySnapshot(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("model-a", 7, "a"))).IsAccepted());
    ASSERT_TRUE(
        directory.ApplySnapshot(MakeSnapshot("worker-b", "instance-b", 1, MakePlugin("model-a", 7, "a"))).IsAccepted());

    EXPECT_EQ(ModelLookupStatus::kResolved, directory.ResolveModel(7).status);
    ASSERT_EQ(directory.ListModels().size(), 1U);
    EXPECT_EQ(directory.ListModels().front().pluginId, "model-a");
}

TEST(WorkerDirectoryTest, ExpiredSnapshotIsNotSelectableOrListed)
{
    WorkerDirectory directory(std::chrono::milliseconds(10));
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(directory.ApplySnapshot(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a")))
                    .IsAccepted());

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    EXPECT_FALSE(directory.Select("plugin-a").has_value());
    EXPECT_TRUE(directory.ListAlgorithms().empty());
    EXPECT_TRUE(directory.ListPlugins().empty());
    EXPECT_TRUE(directory.ListModels().empty());
}

TEST(WorkerDirectoryTest, SelectRouteExcludesFullWorkerAndDuplicateRefreshesFreshness)
{
    WorkerDirectory directory(std::chrono::milliseconds(30));
    directory.RegisterWorker("worker-full", "instance-full");
    directory.RegisterWorker("worker-ready", "instance-ready");
    auto fullSnapshot = MakeSnapshot("worker-full", "instance-full", 1, MakePlugin("plugin-a", 1, "a"));
    fullSnapshot.activeTasks = fullSnapshot.maxTasks;
    const auto readySnapshot = MakeSnapshot("worker-ready", "instance-ready", 1, MakePlugin("plugin-a", 1, "a"));
    ASSERT_TRUE(directory.ApplySnapshot(fullSnapshot).IsAccepted());
    ASSERT_TRUE(directory.ApplySnapshot(readySnapshot).IsAccepted());

    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(SnapshotApplyStatus::kDuplicate, directory.ApplySnapshot(readySnapshot).status);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));

    const auto selected = directory.SelectRoute("plugin-a");
    ASSERT_TRUE(selected.has_value());
    EXPECT_EQ("worker-ready", selected->endpoint);
}

TEST(WorkerDirectoryTest, RejectsInvalidLegacyPluginRoute)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    auto snapshot = MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a"));
    snapshot.legacyPluginRoutes.front().set_route_key("invalid//route");

    EXPECT_EQ(SnapshotApplyStatus::kInvalid, directory.ApplySnapshot(snapshot).status);
    EXPECT_FALSE(directory.SelectRoute("plugin-a").has_value());
}

TEST(WorkerDirectoryTest, ResolvesLegacyPluginRouteAndRejectsAmbiguity)
{
    WorkerDirectory directory;
    directory.RegisterWorker("worker-a", "instance-a");
    directory.RegisterWorker("worker-b", "instance-b");
    auto first = MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a"));
    first.supportedRouteKeys = {"model/1"};
    first.legacyPluginRoutes.front().set_route_key("model/1");
    ASSERT_TRUE(directory.ApplySnapshot(first).IsAccepted());

    const auto resolved = directory.ResolveLegacyPluginRoute("plugin-a");
    EXPECT_EQ(LegacyRouteLookupStatus::kResolved, resolved.status);
    EXPECT_EQ("model/1", resolved.routeKey);
    EXPECT_EQ(LegacyRouteLookupStatus::kNotFound, directory.ResolveLegacyPluginRoute("missing").status);

    auto second = MakeSnapshot("worker-b", "instance-b", 1, MakePlugin("plugin-a", 1, "a"));
    second.supportedRouteKeys = {"model/2"};
    second.legacyPluginRoutes.front().set_route_key("model/2");
    ASSERT_TRUE(directory.ApplySnapshot(second).IsAccepted());
    EXPECT_EQ(LegacyRouteLookupStatus::kAmbiguous, directory.ResolveLegacyPluginRoute("plugin-a").status);
}

}  // namespace
}  // namespace dcp

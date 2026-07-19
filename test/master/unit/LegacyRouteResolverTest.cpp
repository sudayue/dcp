#include <chrono>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "Scheduler/LegacyRouteResolver.h"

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

TEST(LegacyRouteResolverTest, ResolvesPluginRouteAndRejectsAmbiguity)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    directory.RegisterWorker("worker-b", "instance-b");
    auto first = MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a"));
    first.supportedRouteKeys = {"model/1"};
    first.legacyPluginRoutes.front().set_route_key("model/1");
    ASSERT_TRUE(resolver.ApplySnapshotWithCompat(first).IsAccepted());

    const auto resolved = resolver.ResolvePluginRoute("plugin-a");
    EXPECT_EQ(LegacyRouteLookupStatus::kResolved, resolved.status);
    EXPECT_EQ("model/1", resolved.routeKey);
    EXPECT_EQ(LegacyRouteLookupStatus::kNotFound, resolver.ResolvePluginRoute("missing").status);

    auto second = MakeSnapshot("worker-b", "instance-b", 1, MakePlugin("plugin-a", 1, "a"));
    second.supportedRouteKeys = {"model/2"};
    second.legacyPluginRoutes.front().set_route_key("model/2");
    ASSERT_TRUE(resolver.ApplySnapshotWithCompat(second).IsAccepted());
    EXPECT_EQ(LegacyRouteLookupStatus::kAmbiguous, resolver.ResolvePluginRoute("plugin-a").status);
}

TEST(LegacyRouteResolverTest, ApplySnapshotWithCompatAppliesRouteKeyCoreOnAccepted)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(resolver.ApplySnapshotWithCompat(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a")))
                    .IsAccepted());
    // route_key 核心已写入 WorkerDirectory，可被调度选择。
    ASSERT_TRUE(directory.SelectRoute("plugin-a").has_value());
    // 兼容字段已存储，plugin_id 可解析。
    EXPECT_EQ(LegacyRouteLookupStatus::kResolved, resolver.ResolvePluginRoute("plugin-a").status);
}

TEST(LegacyRouteResolverTest, RejectsInvalidLegacyPluginRoute)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    auto snapshot = MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a"));
    snapshot.legacyPluginRoutes.front().set_route_key("invalid//route");

    EXPECT_EQ(SnapshotApplyStatus::kInvalid, resolver.ApplySnapshotWithCompat(snapshot).status);
    EXPECT_FALSE(directory.SelectRoute("plugin-a").has_value());
}

TEST(LegacyRouteResolverTest, CatalogConflictIsReportedAndRejectedAtomically)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    directory.RegisterWorker("worker-b", "instance-b");
    ASSERT_TRUE(resolver.ApplySnapshotWithCompat(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 7, "a")))
                    .IsAccepted());

    const auto conflict =
        resolver.ApplySnapshotWithCompat(MakeSnapshot("worker-b", "instance-b", 1, MakePlugin("plugin-b", 7, "b")));
    EXPECT_EQ(SnapshotApplyStatus::kConflict, conflict.status);
    EXPECT_EQ(LegacyRouteLookupStatus::kNotFound, resolver.ResolvePluginRoute("plugin-b").status);
}

TEST(LegacyRouteResolverTest, HostPluginIsExcludedFromModelIndex)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(
        resolver.ApplySnapshotWithCompat(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("host-a", -1, "a", "host")))
            .IsAccepted());

    EXPECT_TRUE(resolver.ListModels().empty());
    ASSERT_EQ(resolver.ListAlgorithms().size(), 1U);
    EXPECT_EQ(resolver.ListAlgorithms().front().name, "a");
}

TEST(LegacyRouteResolverTest, HostPluginCannotDeclareModelIdInSnapshot)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    const auto invalidSnapshot = MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("host-a", 7, "a", "host"));

    EXPECT_EQ(SnapshotApplyStatus::kInvalid, resolver.ApplySnapshotWithCompat(invalidSnapshot).status);
    EXPECT_FALSE(directory.SelectRoute("host-a").has_value());
}

TEST(LegacyRouteResolverTest, SameModelCanBeAdvertisedByMultipleWorkers)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    directory.RegisterWorker("worker-b", "instance-b");
    ASSERT_TRUE(
        resolver.ApplySnapshotWithCompat(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("model-a", 7, "a")))
            .IsAccepted());
    ASSERT_TRUE(
        resolver.ApplySnapshotWithCompat(MakeSnapshot("worker-b", "instance-b", 1, MakePlugin("model-a", 7, "a")))
            .IsAccepted());

    ASSERT_EQ(resolver.ListModels().size(), 1U);
    EXPECT_EQ(resolver.ListModels().front().pluginId, "model-a");
    EXPECT_EQ(resolver.ListModels().front().modelId, 7);
}

TEST(LegacyRouteResolverTest, OnWorkerRemovedClearsCompatData)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(resolver.ApplySnapshotWithCompat(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a")))
                    .IsAccepted());
    ASSERT_EQ(LegacyRouteLookupStatus::kResolved, resolver.ResolvePluginRoute("plugin-a").status);

    // 实例不匹配不清除。
    resolver.OnWorkerRemoved("worker-a", "instance-other");
    EXPECT_EQ(LegacyRouteLookupStatus::kResolved, resolver.ResolvePluginRoute("plugin-a").status);

    resolver.OnWorkerRemoved("worker-a", "instance-a");
    EXPECT_EQ(LegacyRouteLookupStatus::kNotFound, resolver.ResolvePluginRoute("plugin-a").status);
    // route_key 核心不受影响（OnWorkerRemoved 只清兼容数据）。
    EXPECT_TRUE(directory.SelectRoute("plugin-a").has_value());
}

TEST(LegacyRouteResolverTest, ExpiredSnapshotExcludedFromLegacyQueries)
{
    WorkerDirectory directory(std::chrono::milliseconds(10));
    LegacyRouteResolver resolver(&directory);
    directory.RegisterWorker("worker-a", "instance-a");
    ASSERT_TRUE(resolver.ApplySnapshotWithCompat(MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a")))
                    .IsAccepted());

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    EXPECT_EQ(LegacyRouteLookupStatus::kNotFound, resolver.ResolvePluginRoute("plugin-a").status);
    EXPECT_TRUE(resolver.ListModels().empty());
    EXPECT_TRUE(resolver.ListAlgorithms().empty());
}

}  // namespace
}  // namespace dcp

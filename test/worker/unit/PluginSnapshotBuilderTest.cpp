/**
 * @file PluginSnapshotBuilderTest.cpp
 * @brief Plugin 快照构建模块单元测试
 */

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Plugin/Snapshot/PluginSnapshotBuilder.h"
#include "Runtime/WorkerSnapshotState.h"

namespace dcp {
namespace {

PluginRegistrationClaim MakeClaim(const std::string& routeKey, const std::string& instanceId, std::int64_t pluginId,
                                  std::vector<std::string> capabilities)
{
    PluginRegistrationClaim claim;
    claim.routeKey = routeKey;
    claim.instanceId = instanceId;
    claim.advertisedEndpoint = "127.0.0.1:9001";
    claim.pluginVersion = "1.0.0";
    claim.pluginType = routeKey.rfind("host/", 0) == 0 ? "host" : "model";
    claim.metadataDigest = "digest-" + routeKey;
    claim.modelInfo = claim.pluginType == "model" ? R"({"name":"demo"})" : "";
    claim.protocolVersion = 3;
    claim.port = 9001;
    claim.pluginId = pluginId;
    claim.functions = std::move(capabilities);
    claim.leaseTtl = std::chrono::seconds(30);
    return claim;
}

const dcp::v1::PluginInstanceSnapshot* FindPlugin(const WorkerPluginProjection& projection, const std::string& routeKey)
{
    const auto iterator = std::find_if(projection.plugins.begin(), projection.plugins.end(),
                                       [&routeKey](const auto& plugin) { return plugin.route_key() == routeKey; });
    return iterator == projection.plugins.end() ? nullptr : &*iterator;
}

TEST(PluginSnapshotBuilderTest, BuildsTypedModelAndHostProjectionFromOneDirectoryCapture)
{
    PluginRuntimeDirectory directory;
    ASSERT_TRUE(directory.Register(MakeClaim("model/7", "model-instance", 7, {"predict"})).IsSuccess());
    ASSERT_TRUE(
        directory.Register(MakeClaim("host/1001", "host-instance", 1001, {"calculate", "simulate"})).IsSuccess());
    ASSERT_TRUE(
        directory.Register(MakeClaim("host/1001", "host-replica", 1001, {"calculate", "simulate"})).IsSuccess());
    const PluginDirectorySnapshot directorySnapshot = directory.RefreshAndCaptureSnapshot();
    PluginSnapshotBuilder builder;

    const WorkerPluginProjection projection = builder.Build(directorySnapshot);

    EXPECT_EQ(directorySnapshot.sourceGeneration, projection.sourceGeneration);
    EXPECT_EQ((std::vector<std::string>{"host/1001", "model/7"}), projection.supportedRouteKeys);
    ASSERT_EQ(3U, projection.plugins.size());

    const auto* model = FindPlugin(projection, "model/7");
    ASSERT_NE(nullptr, model);
    EXPECT_EQ("model-instance", model->instance_id());
    EXPECT_EQ("127.0.0.1:9001", model->advertised_endpoint());
    EXPECT_EQ(9001, model->port());
    EXPECT_EQ("1.0.0", model->plugin_version());
    EXPECT_EQ("digest-model/7", model->metadata_digest());
    EXPECT_EQ(dcp::v1::PLUGIN_TYPE_MODEL, model->plugin_descriptor().type());
    EXPECT_EQ(7, model->plugin_descriptor().plugin_id());
    EXPECT_EQ("predict", model->plugin_descriptor().model().algorithm());
    EXPECT_EQ(R"({"name":"demo"})", model->model_info_json());

    const auto* host = FindPlugin(projection, "host/1001");
    ASSERT_NE(nullptr, host);
    EXPECT_EQ(dcp::v1::PLUGIN_TYPE_HOST, host->plugin_descriptor().type());
    EXPECT_EQ(1001, host->plugin_descriptor().plugin_id());
    EXPECT_EQ(2, host->plugin_descriptor().host().capabilities_size());
    EXPECT_EQ("calculate", host->plugin_descriptor().host().capabilities(0));
    EXPECT_EQ("simulate", host->plugin_descriptor().host().capabilities(1));
    EXPECT_TRUE(host->model_info_json().empty());
}

TEST(PluginSnapshotBuilderTest, PublishesExpiredRemovalWithNewGeneration)
{
    auto now = std::chrono::steady_clock::now();
    PluginRegistryOptions registryOptions;
    registryOptions.clockNow = [&now]() { return now; };
    PluginRuntimeDirectory directory(registryOptions);
    std::size_t removedCount = 0;
    directory.SetRemovedCallback([&removedCount](const auto&) { ++removedCount; });
    ASSERT_TRUE(directory.Register(MakeClaim("model/7", "model-instance", 7, {"predict"})).IsSuccess());
    PluginSnapshotBuilder builder;
    WorkerSnapshotState snapshotState("127.0.0.1:8010", "worker-instance");
    WorkerPluginProjection initialProjection = builder.Build(directory.RefreshAndCaptureSnapshot());
    const std::uint64_t registeredGeneration = initialProjection.sourceGeneration;
    ASSERT_TRUE(snapshotState.UpdatePlugins(initialProjection.sourceGeneration, std::move(initialProjection.plugins),
                                            std::move(initialProjection.supportedRouteKeys)));
    const std::uint64_t initialRevision = snapshotState.Capture().revision();
    now += std::chrono::seconds(31);

    WorkerPluginProjection afterMaintenance = builder.Build(directory.RefreshAndCaptureSnapshot());

    EXPECT_EQ(1U, removedCount);
    EXPECT_TRUE(afterMaintenance.plugins.empty());
    EXPECT_TRUE(afterMaintenance.supportedRouteKeys.empty());
    EXPECT_GT(afterMaintenance.sourceGeneration, registeredGeneration);
    ASSERT_TRUE(snapshotState.UpdatePlugins(afterMaintenance.sourceGeneration, std::move(afterMaintenance.plugins),
                                            std::move(afterMaintenance.supportedRouteKeys)));
    const dcp::v1::ReportWorkerSnapshotRequest publishedSnapshot = snapshotState.Capture();
    EXPECT_EQ(0, publishedSnapshot.plugins_size());
    EXPECT_GT(publishedSnapshot.revision(), initialRevision);
}

}  // namespace
}  // namespace dcp

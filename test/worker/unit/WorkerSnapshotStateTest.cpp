/**
 * @file WorkerSnapshotStateTest.cpp
 * @brief Worker 一致性快照状态单元测试
 */

#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Runtime/WorkerSnapshotState.h"

namespace dcp {
namespace {

dcp::v1::PluginInstanceSnapshot MakePlugin(const std::string& routeKey, const std::string& instanceId)
{
    dcp::v1::PluginInstanceSnapshot plugin;
    plugin.set_route_key(routeKey);
    plugin.set_instance_id(instanceId);
    plugin.set_advertised_endpoint("127.0.0.1:9001");
    return plugin;
}

TEST(WorkerSnapshotStateTest, SameRevisionAlwaysSerializesSameSnapshot)
{
    WorkerSnapshotState state("worker-a", "instance-a");
    ASSERT_TRUE(state.UpdateLoad({1, 4, 1}));
    ASSERT_TRUE(state.UpdatePlugins(1, {MakePlugin("model/7", "plugin-a")}, {"model/7"}));

    const auto first = state.Capture();
    const auto second = state.Capture();

    EXPECT_EQ(first.revision(), second.revision());
    EXPECT_EQ(first.SerializeAsString(), second.SerializeAsString());
}

TEST(WorkerSnapshotStateTest, ContentChangeAdvancesRevisionExactlyOnce)
{
    WorkerSnapshotState state("worker-a", "instance-a");
    ASSERT_TRUE(state.UpdateLoad({0, 4, 1}));
    const std::uint64_t initialRevision = state.Capture().revision();

    EXPECT_FALSE(state.UpdateLoad({0, 4, 2}));
    EXPECT_EQ(initialRevision, state.Capture().revision());
    EXPECT_TRUE(state.UpdateLoad({1, 4, 3}));
    EXPECT_EQ(initialRevision + 1, state.Capture().revision());
}

TEST(WorkerSnapshotStateTest, LateSourceGenerationCannotRollbackProjection)
{
    WorkerSnapshotState state("worker-a", "instance-a");
    ASSERT_TRUE(state.UpdatePlugins(2, {MakePlugin("model/8", "plugin-new")}, {"model/8"}));

    EXPECT_FALSE(state.UpdatePlugins(1, {MakePlugin("model/7", "plugin-old")}, {"model/7"}));

    const auto snapshot = state.Capture();
    ASSERT_EQ(1, snapshot.plugins_size());
    EXPECT_EQ("model/8", snapshot.plugins(0).route_key());
    ASSERT_EQ(1, snapshot.supported_route_keys_size());
    EXPECT_EQ("model/8", snapshot.supported_route_keys(0));
}

TEST(WorkerSnapshotStateTest, CanonicalOrderingAvoidsSpuriousRevision)
{
    WorkerSnapshotState state("worker-a", "instance-a");
    ASSERT_TRUE(state.UpdatePlugins(1, {MakePlugin("model/8", "plugin-b"), MakePlugin("model/7", "plugin-a")},
                                    {"model/8", "model/7"}));
    const std::uint64_t revision = state.Capture().revision();

    EXPECT_FALSE(state.UpdatePlugins(2, {MakePlugin("model/7", "plugin-a"), MakePlugin("model/8", "plugin-b")},
                                     {"model/7", "model/8"}));
    EXPECT_EQ(revision, state.Capture().revision());
}

}  // namespace
}  // namespace dcp

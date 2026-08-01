/**
 * @file PluginTypesTest.cpp
 * @brief Worker 进程内 PluginTypes 类型测试
 */

#include <gtest/gtest.h>

#include "Plugin/PluginTypes.h"

namespace {

using namespace dcp::worker;

TEST(WorkerPluginTypes, PluginDescriptorDefaults)
{
    PluginDescriptor descriptor;
    EXPECT_EQ(descriptor.pluginId, 0);
    EXPECT_EQ(descriptor.kind, PluginKind::kModel);
    EXPECT_TRUE(descriptor.contractDigest.empty());
    EXPECT_TRUE(descriptor.modelInfoJson.empty());
    EXPECT_TRUE(descriptor.capabilities.empty());
}

TEST(WorkerPluginTypes, RegisterPluginCommandFields)
{
    RegisterPluginCommand command;
    command.descriptor.pluginId = 42;
    command.descriptor.kind = PluginKind::kModel;
    command.descriptor.contractDigest = "sha256:abc";
    command.descriptor.modelInfoJson = R"({"freq":200})";
    command.instanceId = "inst-1";
    command.rpcEndpoint = "127.0.0.1:9000";
    command.processId = 1234;
    command.protocolVersion = 1;

    EXPECT_EQ(command.descriptor.pluginId, 42);
    EXPECT_EQ(command.instanceId, "inst-1");
    EXPECT_EQ(command.processId, 1234);
    EXPECT_EQ(command.protocolVersion, 1U);
}

TEST(WorkerPluginTypes, PluginInstanceDefaults)
{
    PluginInstance instance;
    EXPECT_EQ(instance.processId, 0);
    EXPECT_EQ(instance.protocolVersion, 0U);
    EXPECT_EQ(instance.healthFailures, 0U);
    EXPECT_TRUE(instance.instanceId.empty());
}

TEST(WorkerPluginTypes, PluginTargetFields)
{
    PluginTarget target;
    target.instanceId = "inst-2";
    target.rpcEndpoint = "127.0.0.1:9001";

    EXPECT_EQ(target.instanceId, "inst-2");
    EXPECT_EQ(target.rpcEndpoint, "127.0.0.1:9001");
}

TEST(WorkerPluginTypes, PluginLeaseTokenFields)
{
    PluginLeaseToken token;
    token.instanceId = "inst-3";
    token.rpcEndpoint = "127.0.0.1:9002";
    token.leaseDeadline = TimePoint{} + std::chrono::seconds(30);

    EXPECT_EQ(token.instanceId, "inst-3");
    EXPECT_GT(token.leaseDeadline, TimePoint{});
}

TEST(WorkerPluginTypes, PluginRemovedFields)
{
    PluginRemoved removed;
    removed.instance.instanceId = "inst-4";
    removed.reason = PluginRemovalReason::kLeaseExpired;

    EXPECT_EQ(removed.instance.instanceId, "inst-4");
    EXPECT_EQ(removed.reason, PluginRemovalReason::kLeaseExpired);
}

TEST(WorkerPluginTypes, PluginProjectionDefaults)
{
    PluginProjection projection;
    EXPECT_EQ(projection.generation, 0U);
    EXPECT_TRUE(projection.plugins.empty());
}

TEST(WorkerPluginTypes, PluginKindValues)
{
    EXPECT_NE(PluginKind::kModel, PluginKind::kHost);
}

TEST(WorkerPluginTypes, PluginRemovalReasonValues)
{
    EXPECT_NE(PluginRemovalReason::kExplicitUnregister, PluginRemovalReason::kLeaseExpired);
    EXPECT_NE(PluginRemovalReason::kHealthCheckFailed, PluginRemovalReason::kWorkerStopping);
}

}  // namespace

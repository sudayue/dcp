/**
 * @file PluginTypesTest.cpp
 * @brief Worker 进程内 PluginTypes 类型测试
 */

#include <gtest/gtest.h>

#include "Plugin/PluginTypes.h"

namespace {

using namespace dcp::worker;

TEST(WorkerPluginTypes, RegisterPluginCommandFields)
{
    RegisterPluginCommand command;
    command.identity.key.id = 42;
    command.identity.key.type = PluginKind::kModel;
    command.instanceId = "inst-1";
    command.rpcEndpoint = "127.0.0.1:9000";

    EXPECT_EQ(command.identity.key.id, 42);
    EXPECT_EQ(command.identity.key.type, PluginKind::kModel);
    EXPECT_EQ(command.instanceId, "inst-1");
    EXPECT_EQ(command.rpcEndpoint, "127.0.0.1:9000");
}

TEST(WorkerPluginTypes, PluginInstanceDefaults)
{
    PluginInstance instance;
    EXPECT_TRUE(instance.instanceId.empty());
    EXPECT_TRUE(instance.identity.name.empty());
}

TEST(WorkerPluginTypes, PluginTargetFields)
{
    PluginTarget target;
    target.instanceId = "inst-2";
    target.rpcEndpoint = "127.0.0.1:9001";

    EXPECT_EQ(target.instanceId, "inst-2");
    EXPECT_EQ(target.rpcEndpoint, "127.0.0.1:9001");
}

TEST(WorkerPluginTypes, RuntimeTokenFields)
{
    RuntimeToken token;
    token.rpcEndpoint = "127.0.0.1:9002";
    token.instanceId = "inst-3";

    EXPECT_EQ(token.instanceId, "inst-3");
    EXPECT_EQ(token.rpcEndpoint, "127.0.0.1:9002");
}

TEST(WorkerPluginTypes, PluginRemovedFields)
{
    PluginRemoved removed;
    removed.instance.instanceId = "inst-4";
    removed.reason = PluginRemovalReason::kHeartbeatTimeout;

    EXPECT_EQ(removed.instance.instanceId, "inst-4");
    EXPECT_EQ(removed.reason, PluginRemovalReason::kHeartbeatTimeout);
}

TEST(WorkerPluginTypes, PluginProjectionDefaults)
{
    PluginProjection projection;
    EXPECT_TRUE(projection.plugins.empty());
}

TEST(WorkerPluginTypes, PluginKindValues)
{
    EXPECT_NE(PluginKind::kModel, PluginKind::kHost);
}

TEST(WorkerPluginTypes, PluginRemovalReasonValues)
{
    EXPECT_NE(PluginRemovalReason::kHeartbeatTimeout, PluginRemovalReason::kWorkerStopping);
    EXPECT_NE(PluginRemovalReason::kCalculateTransportFailed, PluginRemovalReason::kRuntimeReplaced);
}

}  // namespace

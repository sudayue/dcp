/**
 * @file SmokeTest.cpp
 * @brief 冒烟测试
 *
 * 验证核心组件可正常工作。
 */

#include <gtest/gtest.h>

#include "operation_status.pb.h"
#include "worker_control.pb.h"

TEST(SmokeTest, OperationStatusCanRepresentSuccess)
{
    dcp::v1::OperationStatus status;
    status.set_code(dcp::v1::OPERATION_CODE_OK);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, status.code());
}

TEST(SmokeTest, PluginInstanceSnapshotRpcEndpointField8)
{
    dcp::v1::PluginInstanceSnapshot snapshot;
    snapshot.set_rpc_endpoint("10.0.0.1:8721");
    snapshot.set_instance_id("test-instance");
    snapshot.set_process_id(1234);
    EXPECT_EQ("10.0.0.1:8721", snapshot.rpc_endpoint());
    EXPECT_EQ(8, snapshot.GetDescriptor()->FindFieldByName("rpc_endpoint")->number());
}

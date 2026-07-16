/**
 * @file WorkerChannelPoolTest.cpp
 * @brief Channel 管理器单元测试
 */

#include <string>

#include <gtest/gtest.h>

#include "Scheduler/WorkerChannelPool.h"

namespace dcp {
namespace {

TEST(WorkerChannelPoolTest, EmptyEndpointReturnsNull)
{
    WorkerChannelOptions opts;
    WorkerChannelPool channelPool(opts);

    EXPECT_EQ(channelPool.GetChannel(""), nullptr);
}

TEST(WorkerChannelPoolTest, ReusesEndpointChannel)
{
    WorkerChannelOptions opts;
    WorkerChannelPool channelPool(opts);

    brpc::Channel* first = channelPool.GetChannel("127.0.0.1:8720");
    ASSERT_NE(first, nullptr);
    EXPECT_EQ(channelPool.GetChannel("127.0.0.1:8720"), first);
}

}  // namespace
}  // namespace dcp

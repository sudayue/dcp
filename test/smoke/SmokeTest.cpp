/**
 * @file SmokeTest.cpp
 * @brief 冒烟测试
 *
 * 验证核心组件可正常工作。
 */

#include "model/JobModel.h"

#include <gtest/gtest.h>

TEST(SmokeTest, ErrorCodeValues) {
    EXPECT_EQ(static_cast<int32_t>(dcp::ErrorCode::kInvalidArgument), 1001);
}

TEST(SmokeTest, TaskStatusToStringWorks) {
    EXPECT_EQ(dcp::TaskStatusToString(dcp::TaskStatus::kPending), "PENDING");
    EXPECT_EQ(dcp::TaskStatusToString(dcp::TaskStatus::kRunning), "RUNNING");
    EXPECT_EQ(dcp::TaskStatusToString(dcp::TaskStatus::kSuccess), "SUCCESS");
}

TEST(SmokeTest, JobStatusToStringWorks) {
    EXPECT_EQ(dcp::JobStatusToString(dcp::JobStatus::kPending), "PENDING");
    EXPECT_EQ(dcp::JobStatusToString(dcp::JobStatus::kRunning), "RUNNING");
    EXPECT_EQ(dcp::JobStatusToString(dcp::JobStatus::kSuccess), "SUCCESS");
}

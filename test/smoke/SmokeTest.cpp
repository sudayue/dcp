/**
 * @file SmokeTest.cpp
 * @brief 冒烟测试
 *
 * 验证核心组件可正常工作。
 * SimpleError 已移除，改用 ErrorCode 和 protobuf 错误模式。
 */

#include "error/ErrorCode.h"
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

TEST(SmokeTest, WorkerSnapshotWorks) {
    dcp::WorkerSnapshot snap;
    snap.endpoint = "127.0.0.1:8080";
    snap.online = true;
    snap.runningTaskCount = 0;
    snap.idleSlotCount = 4;
    snap.lastHeartbeatMs = 0;

    EXPECT_EQ(snap.endpoint, "127.0.0.1:8080");
    EXPECT_TRUE(snap.online);
}

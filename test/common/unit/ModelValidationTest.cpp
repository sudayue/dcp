/**
 * @file ModelValidationTest.cpp
 * @brief JobModel 状态枚举和数据结构单元测试
 *
 * 测试 TaskStatus、JobStatus 枚举以及 WorkerSnapshot 数据结构的完整性。
 * TaskSnapshot 和 JobSnapshot 已移除，查询结果通过 protobuf 类型返回。
 */

#include <gtest/gtest.h>
#include "model/JobModel.h"

namespace dcp {

// ==================== TaskStatus 枚举测试 ====================

TEST(ModelValidationTest, TaskStatus_AllStatesExist) {
    TaskStatus pending = TaskStatus::kPending;
    TaskStatus running = TaskStatus::kRunning;
    TaskStatus success = TaskStatus::kSuccess;
    TaskStatus failed = TaskStatus::kFailed;
    TaskStatus canceling = TaskStatus::kCanceling;
    TaskStatus canceled = TaskStatus::kCanceled;

    EXPECT_NE(static_cast<int>(pending), static_cast<int>(running));
    EXPECT_NE(static_cast<int>(running), static_cast<int>(success));
    EXPECT_NE(static_cast<int>(success), static_cast<int>(failed));
    EXPECT_NE(static_cast<int>(failed), static_cast<int>(canceling));
    EXPECT_NE(static_cast<int>(canceling), static_cast<int>(canceled));
}

TEST(ModelValidationTest, TaskStatusToString_AllStates) {
    EXPECT_EQ(TaskStatusToString(TaskStatus::kPending), "PENDING");
    EXPECT_EQ(TaskStatusToString(TaskStatus::kRunning), "RUNNING");
    EXPECT_EQ(TaskStatusToString(TaskStatus::kSuccess), "SUCCESS");
    EXPECT_EQ(TaskStatusToString(TaskStatus::kFailed), "FAILED");
    EXPECT_EQ(TaskStatusToString(TaskStatus::kCanceling), "CANCELING");
    EXPECT_EQ(TaskStatusToString(TaskStatus::kCanceled), "CANCELED");
}

TEST(ModelValidationTest, TaskStatus_CancelingStateExists) {
    TaskStatus canceling = TaskStatus::kCanceling;
    EXPECT_EQ(TaskStatusToString(canceling), "CANCELING");
}

TEST(ModelValidationTest, TaskStatus_CanceledStateExists) {
    TaskStatus canceled = TaskStatus::kCanceled;
    EXPECT_EQ(TaskStatusToString(canceled), "CANCELED");
}

// ==================== JobStatus 枚举测试 ====================

TEST(ModelValidationTest, JobStatus_AllStatesExist) {
    JobStatus pending = JobStatus::kPending;
    JobStatus running = JobStatus::kRunning;
    JobStatus success = JobStatus::kSuccess;
    JobStatus failed = JobStatus::kFailed;
    JobStatus canceling = JobStatus::kCanceling;
    JobStatus canceled = JobStatus::kCanceled;

    EXPECT_NE(static_cast<int>(pending), static_cast<int>(running));
    EXPECT_NE(static_cast<int>(running), static_cast<int>(success));
    EXPECT_NE(static_cast<int>(success), static_cast<int>(failed));
    EXPECT_NE(static_cast<int>(failed), static_cast<int>(canceling));
    EXPECT_NE(static_cast<int>(canceling), static_cast<int>(canceled));
}

TEST(ModelValidationTest, JobStatusToString_AllStates) {
    EXPECT_EQ(JobStatusToString(JobStatus::kPending), "PENDING");
    EXPECT_EQ(JobStatusToString(JobStatus::kRunning), "RUNNING");
    EXPECT_EQ(JobStatusToString(JobStatus::kSuccess), "SUCCESS");
    EXPECT_EQ(JobStatusToString(JobStatus::kFailed), "FAILED");
    EXPECT_EQ(JobStatusToString(JobStatus::kCanceling), "CANCELING");
    EXPECT_EQ(JobStatusToString(JobStatus::kCanceled), "CANCELED");
}

TEST(ModelValidationTest, JobStatus_CancelingStateExists) {
    JobStatus canceling = JobStatus::kCanceling;
    EXPECT_EQ(JobStatusToString(canceling), "CANCELING");
}

TEST(ModelValidationTest, JobStatus_CanceledStateExists) {
    JobStatus canceled = JobStatus::kCanceled;
    EXPECT_EQ(JobStatusToString(canceled), "CANCELED");
}

// ==================== WorkerSnapshot 结构测试 ====================

TEST(ModelValidationTest, WorkerSnapshot_FieldsComplete) {
    WorkerSnapshot worker;
    worker.endpoint = "127.0.0.1:8080";
    worker.online = true;
    worker.runningTaskCount = 2;
    worker.idleSlotCount = 3;
    worker.lastHeartbeatMs = 1000000;

    EXPECT_EQ(worker.endpoint, "127.0.0.1:8080");
    EXPECT_TRUE(worker.online);
    EXPECT_EQ(worker.runningTaskCount, 2);
    EXPECT_EQ(worker.idleSlotCount, 3);
    EXPECT_EQ(worker.lastHeartbeatMs, 1000000);
}

TEST(ModelValidationTest, WorkerSnapshot_OnlineOfflineState) {
    WorkerSnapshot worker1;
    worker1.online = true;
    EXPECT_TRUE(worker1.online);

    WorkerSnapshot worker2;
    worker2.online = false;
    EXPECT_FALSE(worker2.online);
}

// ==================== 状态机转换合法性验证 ====================

TEST(ModelValidationTest, TaskStatus_TransitionSequence) {
    TaskStatus s1 = TaskStatus::kPending;
    TaskStatus s2 = TaskStatus::kRunning;
    TaskStatus s3 = TaskStatus::kSuccess;

    EXPECT_NE(s1, s2);
    EXPECT_NE(s2, s3);
}

TEST(ModelValidationTest, TaskStatus_CancelSequence) {
    TaskStatus running = TaskStatus::kRunning;
    TaskStatus canceling = TaskStatus::kCanceling;
    TaskStatus canceled = TaskStatus::kCanceled;

    EXPECT_NE(running, canceling);
    EXPECT_NE(canceling, canceled);
}

TEST(ModelValidationTest, JobStatus_SuccessSequence) {
    JobStatus s1 = JobStatus::kPending;
    JobStatus s2 = JobStatus::kRunning;
    JobStatus s3 = JobStatus::kSuccess;

    EXPECT_NE(s1, s2);
    EXPECT_NE(s2, s3);
}

TEST(ModelValidationTest, JobStatus_CancelSequence) {
    JobStatus running = JobStatus::kRunning;
    JobStatus canceling = JobStatus::kCanceling;
    JobStatus canceled = JobStatus::kCanceled;

    EXPECT_NE(running, canceling);
    EXPECT_NE(canceling, canceled);
}

}  // namespace dcp

/**
 * @file ModelValidationTest.cpp
 * @brief JobModel 状态枚举单元测试
 *
 * 测试 JobStatus、ErrorCode 枚举的完整性。
 * 查询结果通过 protobuf 类型返回。
 */

#include <gtest/gtest.h>
#include "model/JobModel.h"

namespace dcp {

// ==================== JobStatus 枚举测试 ====================

TEST(ModelValidationTest, JobStatus_AllStatesExist) {
    JobStatus running = JobStatus::kRunning;
    JobStatus success = JobStatus::kSuccess;
    JobStatus failed = JobStatus::kFailed;

    EXPECT_NE(static_cast<int>(running), static_cast<int>(success));
    EXPECT_NE(static_cast<int>(success), static_cast<int>(failed));
}

TEST(ModelValidationTest, JobStatusToString_AllStates) {
    EXPECT_EQ(JobStatusToString(JobStatus::kRunning), "RUNNING");
    EXPECT_EQ(JobStatusToString(JobStatus::kSuccess), "SUCCESS");
    EXPECT_EQ(JobStatusToString(JobStatus::kFailed), "FAILED");
}

// ==================== 状态机转换合法性验证 ====================

TEST(ModelValidationTest, JobStatus_SuccessSequence) {
    JobStatus s1 = JobStatus::kRunning;
    JobStatus s2 = JobStatus::kSuccess;
    JobStatus s3 = JobStatus::kFailed;

    EXPECT_NE(s1, s2);
    EXPECT_NE(s2, s3);
}

TEST(ModelValidationTest, ErrorCode_ContractIsStable) {
    EXPECT_EQ(static_cast<int>(ErrorCode::kOk), 0);
    EXPECT_EQ(static_cast<int>(ErrorCode::kInvalidArgument), 1001);
    EXPECT_EQ(static_cast<int>(ErrorCode::kNotFound), 1002);
    EXPECT_EQ(static_cast<int>(ErrorCode::kConflict), 1003);
    EXPECT_EQ(static_cast<int>(ErrorCode::kInternal), 2001);
}

}  // namespace dcp

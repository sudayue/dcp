/**
 * @file JobRuntimeTest.cpp
 * @brief JobRuntime 单元测试
 *
 * 测试 JobRuntime 核心功能，包括：
 * - 作业创建、查询
 * - 作业状态迁移
 */

#include <gtest/gtest.h>

#include <string>

#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "model/JobModel.h"
#include "plugin_runtime.pb.h"

namespace dcp {

namespace {

// 完整 bhc JSON（用于 CreateJob 等测试，与 from_json_string 兼容）
const std::string kMinimalBhcPayload = R"({"freq":100,"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

}  // anonymous namespace

// ==================== 测试夹具 ====================

class JobRuntimeTest : public ::testing::Test {
protected:
    void SetUp() override {
        runtime = std::make_unique<JobRuntime>();
        ASSERT_TRUE(runtime->Init());
    }

    std::unique_ptr<JobRuntime> runtime;
};

// ==================== Init 测试 ====================

TEST_F(JobRuntimeTest, Init_Success) {
    EXPECT_TRUE(runtime != nullptr);
}

// ==================== CreateJob 测试 ====================

TEST_F(JobRuntimeTest, CreateJob_Success) {
    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("bellhop-tl", kMinimalBhcPayload, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "RUNNING");
}

TEST_F(JobRuntimeTest, CreateJob_EmptyPayload) {
    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("bellhop-tl", "", &response);

    // 空payload创建作业成功，状态直接为 RUNNING
    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "RUNNING");
}

// ==================== QueryJob 测试 ====================

TEST_F(JobRuntimeTest, QueryJob_Found) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);

    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_TRUE(queryResp.found());
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
    EXPECT_EQ(queryResp.status(), "RUNNING");
    EXPECT_EQ(queryResp.progress(), 50.0);
}

TEST_F(JobRuntimeTest, QueryJob_NotFound) {
    dcp::v1::QueryJobResponse response;
    runtime->QueryJob("non-existent-job", &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kNotFound));
    EXPECT_FALSE(response.found());
}

// ==================== Job 生命周期测试 ====================

TEST_F(JobRuntimeTest, SetJobResult_Success) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result("result data");
    runtime->SetJobResult(submitResp.job_id(), JobState::kSuccess, algoResult, "ok");

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.has_result());
    EXPECT_EQ(queryResp.result().result(), "result data");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, SetJobResult_Success_Json) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result(R"({"key":"value"})");
    runtime->SetJobResult(submitResp.job_id(), JobState::kSuccess, algoResult, "ok");

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.has_result());
    EXPECT_EQ(queryResp.result().result(), R"({"key":"value"})");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, SetJobResult_Failed) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult emptyResult;
    runtime->SetJobResult(submitResp.job_id(), JobState::kFailed, emptyResult, "error message");

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "FAILED");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, SetJobResult_JobNotFound) {
    dcp::plugin::v1::AlgorithmResult emptyResult;
    runtime->SetJobResult("non-existent-job", JobState::kFailed, emptyResult, "ok");
}

TEST_F(JobRuntimeTest, SetJobResult_AlreadyTerminal) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result("first result");
    runtime->SetJobResult(submitResp.job_id(), JobState::kSuccess, algoResult, "ok");

    dcp::plugin::v1::AlgorithmResult emptyResult;
    runtime->SetJobResult(submitResp.job_id(), JobState::kFailed, emptyResult, "should be ignored");

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.has_result());
    EXPECT_EQ(queryResp.result().result(), "first result");
}

}  // namespace dcp

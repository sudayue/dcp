/**
 * @file JobRuntimeTest.cpp
 * @brief JobRuntime 单元测试
 *
 * 测试 JobRuntime 核心功能，包括：
 * - 作业创建、查询
 * - 作业状态迁移
 */

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <thread>

#include "Job/JobRuntime.h"
#include "scheduler.pb.h"
#include "Job/JobModel.h"
#include "plugin_runtime.pb.h"

namespace dcp {

namespace {

// 完整 bhc JSON（用于 CreateJob 等测试，与 from_json_string 兼容）
const std::string kMinimalBhcPayload =
    R"({"freq":100,"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

}  // anonymous namespace

// ==================== 测试夹具 ====================

class JobRuntimeTest : public ::testing::Test
{
protected:
    void SetUp() override { runtime = std::make_unique<JobRuntime>(); }

    std::unique_ptr<JobRuntime> runtime;
};

TEST(JobRuntimeLifecycleTest, DestructionWakesEvictionThreadPromptly)
{
    auto runtime = std::make_unique<JobRuntime>();
    dcp::v1::JobResponse response;
    runtime->CreateJob(kMinimalBhcPayload, &response);
    ASSERT_EQ(response.code(), 0);

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const auto destructionStartedAt = std::chrono::steady_clock::now();
    runtime.reset();
    const auto destructionLatency =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - destructionStartedAt);

    EXPECT_LT(destructionLatency.count(), 1000);
}

// ==================== CreateJob 测试 ====================

TEST_F(JobRuntimeTest, CreateJob_Success)
{
    dcp::v1::JobResponse response;
    runtime->CreateJob(kMinimalBhcPayload, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "RUNNING");
}

TEST_F(JobRuntimeTest, CreateJob_EmptyPayload)
{
    dcp::v1::JobResponse response;
    runtime->CreateJob("", &response);

    // 空payload创建作业成功，状态直接为 RUNNING
    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "RUNNING");
}

// ==================== QueryJob 测试 ====================

TEST_F(JobRuntimeTest, QueryJob_Found)
{
    dcp::v1::JobResponse submitResp;
    runtime->CreateJob(kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);

    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_TRUE(queryResp.found());
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
    EXPECT_EQ(queryResp.status(), "RUNNING");
    EXPECT_EQ(queryResp.progress(), 50.0);
}

TEST_F(JobRuntimeTest, QueryJob_NotFound)
{
    dcp::v1::QueryJobResponse response;
    runtime->QueryJob("non-existent-job", &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kNotFound));
    EXPECT_FALSE(response.found());
}

// ==================== CompleteJob 测试（async 路径）====================

TEST_F(JobRuntimeTest, CompleteJob_Success)
{
    dcp::v1::JobResponse submitResp;
    runtime->CreateJob(kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult algoResult;
    (*algoResult.mutable_result()->mutable_fields())["value"].set_string_value("result data");
    runtime->CompleteJob(submitResp.job_id(), algoResult, "ok", true);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.has_result());
    EXPECT_EQ(queryResp.result().fields().at("value").string_value(), "result data");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, CompleteJob_Success_Json)
{
    dcp::v1::JobResponse submitResp;
    runtime->CreateJob(kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult algoResult;
    (*algoResult.mutable_result()->mutable_fields())["key"].set_string_value("value");
    runtime->CompleteJob(submitResp.job_id(), algoResult, "ok", true);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.has_result());
    EXPECT_EQ(queryResp.result().fields().at("key").string_value(), "value");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, CompleteJob_Failed)
{
    dcp::v1::JobResponse submitResp;
    runtime->CreateJob(kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult emptyResult;
    runtime->CompleteJob(submitResp.job_id(), emptyResult, "error message", false);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "FAILED");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, CompleteJob_JobNotFound)
{
    dcp::plugin::v1::AlgorithmResult emptyResult;
    runtime->CompleteJob("non-existent-job", emptyResult, "ok", false);
    // 不应崩溃
}

TEST_F(JobRuntimeTest, CompleteJob_AlreadyTerminal)
{
    dcp::v1::JobResponse submitResp;
    runtime->CreateJob(kMinimalBhcPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult algoResult;
    (*algoResult.mutable_result()->mutable_fields())["value"].set_string_value("first result");
    runtime->CompleteJob(submitResp.job_id(), algoResult, "ok", true);

    dcp::plugin::v1::AlgorithmResult emptyResult;
    runtime->CompleteJob(submitResp.job_id(), emptyResult, "should be ignored", false);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.has_result());
    EXPECT_EQ(queryResp.result().fields().at("value").string_value(), "first result");
}

// ==================== CompleteJob 测试（sync 回调路径）====================

TEST_F(JobRuntimeTest, CompleteJob_CallbackSuccess)
{
    std::string jobId;
    bool called = false;
    JobState cbState = JobState::kRunning;
    std::string cbResult;

    runtime->CreateJobSync(kMinimalBhcPayload, &jobId,
                           [&](JobState state, const dcp::plugin::v1::AlgorithmResult& result, const std::string&) {
                               called = true;
                               cbState = state;
                               cbResult = result.result().fields().at("value").string_value();
                           });

    EXPECT_FALSE(jobId.empty());

    dcp::plugin::v1::AlgorithmResult algoResult;
    (*algoResult.mutable_result()->mutable_fields())["value"].set_string_value("sync result");
    runtime->CompleteJob(jobId, algoResult, "ok", true);

    EXPECT_TRUE(called);
    EXPECT_EQ(cbState, JobState::kSuccess);
    EXPECT_EQ(cbResult, "sync result");

    // sync job 完成后从 m_jobMap 清理
    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(jobId, &queryResp);
    EXPECT_EQ(queryResp.code(), static_cast<int>(ErrorCode::kNotFound));
}

TEST_F(JobRuntimeTest, CompleteJob_CallbackFailed)
{
    std::string jobId;
    JobState cbState = JobState::kRunning;
    std::string cbMsg;

    runtime->CreateJobSync(kMinimalBhcPayload, &jobId,
                           [&](JobState state, const dcp::plugin::v1::AlgorithmResult&, const std::string& message) {
                               cbState = state;
                               cbMsg = message;
                           });

    dcp::plugin::v1::AlgorithmResult emptyResult;
    runtime->CompleteJob(jobId, emptyResult, "execution error", false);

    EXPECT_EQ(cbState, JobState::kFailed);
    EXPECT_EQ(cbMsg, "execution error");
}

TEST_F(JobRuntimeTest, CreateJobSync_JobExistsBeforeCompletion)
{
    std::string jobId;
    runtime->CreateJobSync(kMinimalBhcPayload, &jobId,
                           [](JobState, const dcp::plugin::v1::AlgorithmResult&, const std::string&) {});

    // 完成前 job 应在 m_jobMap 中（RUNNING 状态）
    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(jobId, &queryResp);
    EXPECT_EQ(queryResp.status(), "RUNNING");
}

}  // namespace dcp

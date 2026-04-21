/**
 * @file JobRuntimeTest.cpp
 * @brief JobRuntime 单元测试
 *
 * 测试 JobRuntime 核心功能，包括：
 * - 作业创建、查询
 * - Worker 注册、注销
 * - 作业状态迁移
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "model/JobModel.h"
#include "plugin_runtime.pb.h"
namespace dcp {

namespace {

// 测试用临时目录
std::string GetTestWorkerListPath() {
    return std::filesystem::temp_directory_path() / "dcp_job_runtime_test_workers.list";
}

// 创建临时 Worker 列表文件
void CreateWorkerListFile(const std::string& path) {
    std::ofstream file(path);
    file << "# Test worker list\n";
    file.close();
}

// 清理临时文件
void CleanupTestFiles(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// 将 JSON 字符串打包为 JsonPayload → Any（测试辅助函数）
google::protobuf::Any PackJsonPayload(const std::string& jsonStr) {
    google::protobuf::Any any;
    dcp::plugin::v1::JsonPayload jsonPayload;
    jsonPayload.set_json(jsonStr);
    any.PackFrom(jsonPayload);
    return any;
}

// 完整 bhc JSON（用于 CreateJob 等测试，与 from_json_string 兼容）
const std::string kMinimalBhcPayload = R"({"freq":100,"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

}  // anonymous namespace

// ==================== 测试夹具 ====================

class JobRuntimeTest : public ::testing::Test {
protected:
    void SetUp() override {
        workerListPath = GetTestWorkerListPath();
        CleanupTestFiles(workerListPath);
        CreateWorkerListFile(workerListPath);

        runtime = std::make_unique<JobRuntime>();
        ASSERT_TRUE(runtime->Init(workerListPath));
    }

    void TearDown() override {
        runtime.reset();
        CleanupTestFiles(workerListPath);
    }

    std::string workerListPath;
    std::unique_ptr<JobRuntime> runtime;
};

// ==================== Init 测试 ====================

TEST_F(JobRuntimeTest, Init_Success) {
    EXPECT_TRUE(runtime != nullptr);
}

TEST_F(JobRuntimeTest, Init_InvalidPath) {
    JobRuntime invalidRuntime;
    EXPECT_FALSE(invalidRuntime.Init("/nonexistent/path/workers.list"));
}

// ==================== CreateJob 测试 ====================

TEST_F(JobRuntimeTest, CreateJob_Success) {
    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("bellhop-tl", PackJsonPayload(kMinimalBhcPayload), &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "RUNNING");
}

TEST_F(JobRuntimeTest, CreateJob_EmptyPayload) {
    dcp::v1::SubmitJobResponse response;
    // 空字符串打包为 Any 也是合法载荷
    runtime->CreateJob("bellhop-tl", PackJsonPayload(""), &response);

    // 空payload创建作业成功，状态直接为 RUNNING
    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "RUNNING");
}

// ==================== QueryJob 测试 ====================

TEST_F(JobRuntimeTest, QueryJob_Found) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", PackJsonPayload(kMinimalBhcPayload), &submitResp);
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

// ==================== RegisterWorker 测试 ====================

TEST_F(JobRuntimeTest, RegisterWorker_NewWorker) {
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9001");

    dcp::v1::RegisterWorkerResponse response;
    runtime->RegisterWorker(request, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_EQ(response.detected_endpoint(), "127.0.0.1:9001");
}

TEST_F(JobRuntimeTest, RegisterWorker_ReRegister) {
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9002");

    // 第一次注册
    dcp::v1::RegisterWorkerResponse response1;
    runtime->RegisterWorker(request, &response1);
    ASSERT_EQ(response1.code(), 0);

    // 重新注册
    dcp::v1::RegisterWorkerResponse response2;
    runtime->RegisterWorker(request, &response2);

    EXPECT_EQ(response2.code(), 0);
}

TEST_F(JobRuntimeTest, RegisterWorker_EmptyEndpoint) {
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("");

    dcp::v1::RegisterWorkerResponse response;
    runtime->RegisterWorker(request, &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kInvalidArgument));
}

// ==================== UnregisterWorker 测试 ====================

TEST_F(JobRuntimeTest, UnregisterWorker_Success) {
    // 先注册
    dcp::v1::RegisterWorkerRequest regRequest;
    regRequest.set_endpoint("127.0.0.1:9004");
    dcp::v1::RegisterWorkerResponse regResponse;
    runtime->RegisterWorker(regRequest, &regResponse);
    ASSERT_EQ(regResponse.code(), 0);

    // 注销
    dcp::v1::UnregisterWorkerRequest unregRequest;
    unregRequest.set_endpoint("127.0.0.1:9004");

    dcp::v1::UnregisterWorkerResponse unregResponse;
    runtime->UnregisterWorker(unregRequest, &unregResponse);

    EXPECT_EQ(unregResponse.code(), 0);
}

TEST_F(JobRuntimeTest, UnregisterWorker_NotFound) {
    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9999");

    dcp::v1::UnregisterWorkerResponse response;
    runtime->UnregisterWorker(request, &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kNotFound));
}

// ==================== Job 生命周期测试 ====================

TEST_F(JobRuntimeTest, SetJobResult_Success_Ref) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", PackJsonPayload(kMinimalBhcPayload), &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    // 构造 AlgorithmResult（FILE_REF）打包到 Any
    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_filename("result.json");
    google::protobuf::Any resultAny;
    resultAny.PackFrom(algoResult);
    runtime->SetJobResult(submitResp.job_id(), JobState::kRef, resultAny, "ok");

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.result().Is<dcp::plugin::v1::AlgorithmResult>());
    dcp::plugin::v1::AlgorithmResult queryResult;
    queryResp.result().UnpackTo(&queryResult);
    EXPECT_EQ(queryResult.result_filename(), "result.json");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, SetJobResult_Success_Data) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", PackJsonPayload(kMinimalBhcPayload), &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    // 构造 AlgorithmResult（JSON）打包到 Any
    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_JSON);
    algoResult.set_result_data(R"({"key":"value"})");
    google::protobuf::Any resultAny;
    resultAny.PackFrom(algoResult);
    runtime->SetJobResult(submitResp.job_id(), JobState::kData, resultAny, "ok");

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.result().Is<dcp::plugin::v1::AlgorithmResult>());
    dcp::plugin::v1::AlgorithmResult queryResult;
    queryResp.result().UnpackTo(&queryResult);
    EXPECT_EQ(queryResult.result_data(), R"({"key":"value"})");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, SetJobResult_Failed) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", PackJsonPayload(kMinimalBhcPayload), &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    google::protobuf::Any emptyAny;
    runtime->SetJobResult(submitResp.job_id(), JobState::kFailed, emptyAny, "error message");

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "FAILED");
    EXPECT_EQ(queryResp.progress(), 100.0);
}

TEST_F(JobRuntimeTest, SetJobResult_JobNotFound) {
    google::protobuf::Any emptyAny;
    runtime->SetJobResult("non-existent-job", JobState::kFailed, emptyAny, "ok");
}

TEST_F(JobRuntimeTest, SetJobResult_AlreadyTerminal) {
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", PackJsonPayload(kMinimalBhcPayload), &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_filename("result");
    google::protobuf::Any resultAny;
    resultAny.PackFrom(algoResult);
    runtime->SetJobResult(submitResp.job_id(), JobState::kRef, resultAny, "ok");

    google::protobuf::Any emptyAny;
    runtime->SetJobResult(submitResp.job_id(), JobState::kFailed, emptyAny, "should be ignored");

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "SUCCESS");
    ASSERT_TRUE(queryResp.result().Is<dcp::plugin::v1::AlgorithmResult>());
    dcp::plugin::v1::AlgorithmResult queryResult;
    queryResp.result().UnpackTo(&queryResult);
    EXPECT_EQ(queryResult.result_filename(), "result");
}

}  // namespace dcp

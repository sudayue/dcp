/**
 * @file JobRuntimeTest.cpp
 * @brief JobRuntime 单元测试
 *
 * 测试 JobRuntime 核心功能，包括：
 * - 作业创建、查询、取消
 * - Worker 注册、注销
 * - 任务状态迁移
 *
 * JobRuntime 统一管理 Job/Task/Worker 的运行时状态。
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "model/JobModel.h"
#include "registry/AlgorithmRegistry.h"
#include "policy/MergePolicy.h"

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

TEST_F(JobRuntimeTest, CreateJob_SingleShard) {
    std::vector<std::string> payloads = {kMinimalBhcPayload};
    std::vector<std::string> shardKeys = {""};

    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "ACCEPTED");
}

TEST_F(JobRuntimeTest, CreateJob_MultipleShards) {
    std::vector<std::string> payloads = {
        kMinimalBhcPayload,
        kMinimalBhcPayload,
        kMinimalBhcPayload
    };
    std::vector<std::string> shardKeys = {"freq100", "freq200", "freq300"};

    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST_F(JobRuntimeTest, CreateJob_EmptyPayloads) {
    std::vector<std::string> payloads;
    std::vector<std::string> shardKeys;

    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &response);

    // 空payload创建作业成功，状态为ACCEPTED，0个任务
    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "ACCEPTED");
}

// ==================== QueryJob 测试 ====================

TEST_F(JobRuntimeTest, QueryJob_Found) {
    std::vector<std::string> payloads = {kMinimalBhcPayload};
    std::vector<std::string> shardKeys = {""};

    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);

    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_TRUE(queryResp.found());
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
    EXPECT_EQ(queryResp.status(), "PENDING");
    EXPECT_EQ(queryResp.task_total(), 1);
}

TEST_F(JobRuntimeTest, QueryJob_NotFound) {
    dcp::v1::QueryJobResponse response;
    runtime->QueryJob("non-existent-job", &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kNotFound));
    EXPECT_FALSE(response.found());
}

// ==================== CancelJob 测试 ====================

TEST_F(JobRuntimeTest, CancelJob_PendingJob) {
    std::vector<std::string> payloads = {kMinimalBhcPayload};
    std::vector<std::string> shardKeys = {""};

    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    runtime->CancelJob(submitResp.job_id(), &cancelResp);

    EXPECT_EQ(cancelResp.code(), 0);
    EXPECT_TRUE(cancelResp.accepted());
    EXPECT_EQ(cancelResp.canceled_task_count(), 1);
    EXPECT_EQ(cancelResp.running_task_count(), 0);
}

TEST_F(JobRuntimeTest, CancelJob_NotFound) {
    dcp::v1::CancelJobResponse response;
    runtime->CancelJob("non-existent-job", &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kNotFound));
}

TEST_F(JobRuntimeTest, CancelJob_AlreadyTerminal) {
    std::vector<std::string> payloads = {kMinimalBhcPayload};
    std::vector<std::string> shardKeys = {""};

    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    // 第一次取消
    dcp::v1::CancelJobResponse cancelResp1;
    runtime->CancelJob(submitResp.job_id(), &cancelResp1);
    ASSERT_EQ(cancelResp1.code(), 0);

    // 再次取消（已处于终态）
    dcp::v1::CancelJobResponse cancelResp2;
    runtime->CancelJob(submitResp.job_id(), &cancelResp2);

    EXPECT_EQ(cancelResp2.code(), static_cast<int>(ErrorCode::kConflict));
    EXPECT_FALSE(cancelResp2.accepted());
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

// ==================== SetTaskRunning 测试 ====================

TEST_F(JobRuntimeTest, SetTaskRunning_Success) {
    // 创建作业
    std::vector<std::string> payloads = {kMinimalBhcPayload};
    std::vector<std::string> shardKeys = {""};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    // 查询获取 taskId
    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 1);

    std::string taskId = queryResp.tasks(0).task_id();
    EXPECT_EQ(queryResp.tasks(0).status(), "PENDING");

    // 设置为 RUNNING
    runtime->SetTaskRunning(taskId);

    // 验证状态变更
    dcp::v1::QueryJobResponse queryResp2;
    runtime->QueryJob(submitResp.job_id(), &queryResp2);
    EXPECT_EQ(queryResp2.tasks(0).status(), "RUNNING");
    EXPECT_EQ(queryResp2.status(), "RUNNING");
}

TEST_F(JobRuntimeTest, SetTaskRunning_NotPending) {
    // 创建作业并取消
    std::vector<std::string> payloads = {kMinimalBhcPayload};
    std::vector<std::string> shardKeys = {""};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    runtime->CancelJob(submitResp.job_id(), &cancelResp);
    ASSERT_EQ(cancelResp.code(), 0);

    // 查询获取 taskId
    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 1);

    std::string taskId = queryResp.tasks(0).task_id();

    // 尝试设置已取消的任务为 RUNNING（应该无效果）
    runtime->SetTaskRunning(taskId);

    // 验证状态仍然是 CANCELED
    dcp::v1::QueryJobResponse queryResp2;
    runtime->QueryJob(submitResp.job_id(), &queryResp2);
    EXPECT_EQ(queryResp2.tasks(0).status(), "CANCELED");
}

// ==================== CompleteTask 测试 ====================

TEST_F(JobRuntimeTest, CompleteTask_Success) {
    // 创建作业并设置为 RUNNING
    std::vector<std::string> payloads = {kMinimalBhcPayload};
    std::vector<std::string> shardKeys = {""};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    std::string taskId = queryResp.tasks(0).task_id();
    runtime->SetTaskRunning(taskId);

    // 完成任务成功
    runtime->CompleteTask(taskId, true, "/path/to/result.json", "ok");

    // 验证作业状态
    dcp::v1::QueryJobResponse queryResp2;
    runtime->QueryJob(submitResp.job_id(), &queryResp2);
    EXPECT_EQ(queryResp2.status(), "SUCCESS");
    EXPECT_EQ(queryResp2.task_success(), 1);
}

TEST_F(JobRuntimeTest, CompleteTask_TaskNotFound) {
    // 完成不存在的任务
    runtime->CompleteTask("non-existent-task", true, "", "ok");
    // 应该无崩溃，仅打印警告日志
}

TEST_F(JobRuntimeTest, CompleteTask_AlreadyTerminal) {
    // 创建作业并完成
    std::vector<std::string> payloads = {kMinimalBhcPayload};
    std::vector<std::string> shardKeys = {""};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("bellhop-tl", payloads, shardKeys, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    std::string taskId = queryResp.tasks(0).task_id();
    runtime->SetTaskRunning(taskId);
    runtime->CompleteTask(taskId, true, "result", "ok");

    // 再次完成（应该被忽略）
    runtime->CompleteTask(taskId, false, "", "should be ignored");

    // 验证状态不变
    dcp::v1::QueryJobResponse queryResp2;
    runtime->QueryJob(submitResp.job_id(), &queryResp2);
    EXPECT_EQ(queryResp2.status(), "SUCCESS");
}

// ==================== AlgorithmRegistry 注入测试 ====================

TEST_F(JobRuntimeTest, SetAlgorithmRegistry_AcceptsNullptr) {
    // SetAlgorithmRegistry(nullptr) 不应崩溃
    EXPECT_NO_THROW(runtime->SetAlgorithmRegistry(nullptr));
}

TEST_F(JobRuntimeTest, SetAlgorithmRegistry_AcceptsRegistry) {
    AlgorithmRegistry registry;
    AlgorithmMeta meta;
    meta.name = "bellhop-tl";
    meta.mergePolicy = MergePolicy::CONCAT;
    meta.resultExtension = "_tlt.txt";
    registry.Register(meta);

    EXPECT_NO_THROW(runtime->SetAlgorithmRegistry(&registry));
}

}  // namespace dcp

/**
 * @file JobRuntimeTest.cpp
 * @brief JobRuntime 单元测试
 *
 * 测试 JobRuntime 核心功能，包括：
 * - 作业创建、查询、取消
 * - Worker 注册、心跳、注销
 * - 任务状态迁移
 * - 租约过期回收
 *
 * JobRuntime 统一管理 Job/Task/Worker 的运行时状态。
 * 原 LeaseManager 和 InMemoryStore 功能已整合到此类中。
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

#include "runtime/JobRuntime.h"
#include "policy/RetryPolicy.h"
#include "scheduler.pb.h"
#include "error/ErrorCode.h"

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

}  // anonymous namespace

// ==================== 测试夹具 ====================

class JobRuntimeTest : public ::testing::Test {
protected:
    void SetUp() override {
        workerListPath = GetTestWorkerListPath();
        CleanupTestFiles(workerListPath);
        CreateWorkerListFile(workerListPath);

        // 使用可注入时间的构造函数
        nowSec = 1000;  // 初始时间
        runtime = std::make_unique<JobRuntime>([this]() { return nowSec; });
        ASSERT_TRUE(runtime->Init(workerListPath));
    }

    void TearDown() override {
        runtime.reset();
        CleanupTestFiles(workerListPath);
    }

    std::string workerListPath;
    uint64_t nowSec;
    std::unique_ptr<JobRuntime> runtime;
};

// ==================== Init 测试 ====================

TEST_F(JobRuntimeTest, Init_Success) {
    EXPECT_TRUE(runtime->GetHeartbeatTimeoutSec() > 0);
    EXPECT_TRUE(runtime->GetLeaseTimeoutSec() > 0);
}

TEST_F(JobRuntimeTest, Init_InvalidPath) {
    JobRuntime invalidRuntime;
    EXPECT_FALSE(invalidRuntime.Init("/nonexistent/path/workers.list"));
}

// ==================== CreateJob 测试 ====================

TEST_F(JobRuntimeTest, CreateJob_SingleShard) {
    std::vector<std::string> payloads = {R"({"freq":100.0})"};

    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("req-001", payloads, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "ACCEPTED");
}

TEST_F(JobRuntimeTest, CreateJob_MultipleShards) {
    std::vector<std::string> payloads = {
        R"({"freq":100.0})",
        R"({"freq":200.0})",
        R"({"freq":300.0})"
    };

    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("req-002", payloads, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST_F(JobRuntimeTest, CreateJob_EmptyPayloads) {
    std::vector<std::string> payloads;

    dcp::v1::SubmitJobResponse response;
    runtime->CreateJob("req-003", payloads, &response);

    // 空payload创建作业成功，状态为ACCEPTED
    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "ACCEPTED");
}

// ==================== QueryJob 测试 ====================

TEST_F(JobRuntimeTest, QueryJob_Found) {
    std::vector<std::string> payloads = {R"({"freq":100.0})"};

    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-004", payloads, &submitResp);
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
    std::vector<std::string> payloads = {R"({"freq":100.0})"};

    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-005", payloads, &submitResp);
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
    std::vector<std::string> payloads = {R"({"freq":100.0})"};

    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-006", payloads, &submitResp);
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

    // 空端点应该被接受（由调用方校验）
    EXPECT_EQ(response.code(), 0);
}

// ==================== Heartbeat 测试 ====================

TEST_F(JobRuntimeTest, Heartbeat_Success) {
    // 先注册
    dcp::v1::RegisterWorkerRequest regRequest;
    regRequest.set_endpoint("127.0.0.1:9003");
    dcp::v1::RegisterWorkerResponse regResponse;
    runtime->RegisterWorker(regRequest, &regResponse);
    ASSERT_EQ(regResponse.code(), 0);

    // 发送心跳
    dcp::v1::HeartbeatRequest hbRequest;
    hbRequest.set_endpoint("127.0.0.1:9003");

    dcp::v1::HeartbeatResponse hbResponse;
    runtime->Heartbeat(hbRequest, &hbResponse);

    EXPECT_EQ(hbResponse.code(), 0);
}

TEST_F(JobRuntimeTest, Heartbeat_WorkerNotFound) {
    dcp::v1::HeartbeatRequest request;
    request.set_endpoint("127.0.0.1:9999");

    dcp::v1::HeartbeatResponse response;
    runtime->Heartbeat(request, &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kNotFound));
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
    std::vector<std::string> payloads = {R"({"freq":100.0})"};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-007", payloads, &submitResp);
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
    std::vector<std::string> payloads = {R"({"freq":100.0})"};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-008", payloads, &submitResp);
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

// ==================== ReportTaskResult 测试 ====================

TEST_F(JobRuntimeTest, ReportTaskResult_Success) {
    // 创建作业并设置为 RUNNING
    std::vector<std::string> payloads = {R"({"freq":100.0})"};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-009", payloads, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    std::string taskId = queryResp.tasks(0).task_id();
    runtime->SetTaskRunning(taskId);

    // 上报成功结果
    dcp::v1::ReportResultRequest reportRequest;
    reportRequest.set_task_id(taskId);
    reportRequest.set_success(true);
    reportRequest.set_result_ref("/path/to/result.json");

    dcp::v1::ReportResultResponse reportResponse;
    runtime->ReportTaskResult(reportRequest, &reportResponse);

    EXPECT_EQ(reportResponse.code(), 0);

    // 验证作业状态
    dcp::v1::QueryJobResponse queryResp2;
    runtime->QueryJob(submitResp.job_id(), &queryResp2);
    EXPECT_EQ(queryResp2.status(), "SUCCESS");
    EXPECT_EQ(queryResp2.task_success(), 1);
}

TEST_F(JobRuntimeTest, ReportTaskResult_FailureWithRetry) {
    // 创建作业并设置为 RUNNING
    std::vector<std::string> payloads = {R"({"freq":100.0})"};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-010", payloads, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    std::string taskId = queryResp.tasks(0).task_id();
    runtime->SetTaskRunning(taskId);

    // 上报失败结果
    dcp::v1::ReportResultRequest reportRequest;
    reportRequest.set_task_id(taskId);
    reportRequest.set_success(false);
    reportRequest.set_message("execution failed");

    dcp::v1::ReportResultResponse reportResponse;
    runtime->ReportTaskResult(reportRequest, &reportResponse);

    EXPECT_EQ(reportResponse.code(), 0);

    // 验证任务回到 PENDING 状态（等待重试）
    dcp::v1::QueryJobResponse queryResp2;
    runtime->QueryJob(submitResp.job_id(), &queryResp2);
    EXPECT_EQ(queryResp2.status(), "PENDING");
}

TEST_F(JobRuntimeTest, ReportTaskResult_TaskNotFound) {
    dcp::v1::ReportResultRequest request;
    request.set_task_id("non-existent-task");
    request.set_success(true);

    dcp::v1::ReportResultResponse response;
    runtime->ReportTaskResult(request, &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kNotFound));
}

TEST_F(JobRuntimeTest, ReportTaskResult_WrongStatus) {
    // 创建作业（任务处于 PENDING 状态）
    std::vector<std::string> payloads = {R"({"freq":100.0})"};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-011", payloads, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    std::string taskId = queryResp.tasks(0).task_id();

    // 尝试上报 PENDING 状态的任务
    dcp::v1::ReportResultRequest reportRequest;
    reportRequest.set_task_id(taskId);
    reportRequest.set_success(true);

    dcp::v1::ReportResultResponse reportResponse;
    runtime->ReportTaskResult(reportRequest, &reportResponse);

    EXPECT_EQ(reportResponse.code(), static_cast<int>(ErrorCode::kConflict));
}

// ==================== QueryWorker 测试 ====================

TEST_F(JobRuntimeTest, QueryWorker_Found) {
    // 注册 Worker
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9005");
    dcp::v1::RegisterWorkerResponse response;
    runtime->RegisterWorker(request, &response);
    ASSERT_EQ(response.code(), 0);

    // 查询 Worker
    WorkerSnapshot snapshot;
    bool found = runtime->QueryWorker("127.0.0.1:9005", &snapshot);

    EXPECT_TRUE(found);
    EXPECT_TRUE(snapshot.online);
    EXPECT_EQ(snapshot.endpoint, "127.0.0.1:9005");
}

TEST_F(JobRuntimeTest, QueryWorker_NotFound) {
    WorkerSnapshot snapshot;
    bool found = runtime->QueryWorker("127.0.0.1:9999", &snapshot);

    EXPECT_FALSE(found);
}

TEST_F(JobRuntimeTest, QueryWorker_Offline) {
    // 注册 Worker
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9006");
    dcp::v1::RegisterWorkerResponse response;
    runtime->RegisterWorker(request, &response);
    ASSERT_EQ(response.code(), 0);

    // 模拟时间流逝（超过心跳超时）
    nowSec += 100;  // 超过默认的 15 秒心跳超时

    // 查询 Worker
    WorkerSnapshot snapshot;
    bool found = runtime->QueryWorker("127.0.0.1:9006", &snapshot);

    EXPECT_TRUE(found);
    EXPECT_FALSE(snapshot.online);  // 应该离线
}

// ==================== GetOnlineWorkerSnapshots 测试 ====================

TEST_F(JobRuntimeTest, GetOnlineWorkerSnapshots_Empty) {
    auto snapshots = runtime->GetOnlineWorkerSnapshots();
    EXPECT_TRUE(snapshots.empty());
}

TEST_F(JobRuntimeTest, GetOnlineWorkerSnapshots_WithWorkers) {
    // 注册多个 Worker
    for (int i = 0; i < 3; ++i) {
        dcp::v1::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:" + std::to_string(9100 + i));
        dcp::v1::RegisterWorkerResponse response;
        runtime->RegisterWorker(request, &response);
        ASSERT_EQ(response.code(), 0);
    }

    auto snapshots = runtime->GetOnlineWorkerSnapshots();
    EXPECT_EQ(snapshots.size(), 3);
}

// ==================== SetRetryPolicy 测试 ====================

TEST_F(JobRuntimeTest, SetRetryPolicy_CustomPolicy) {
    RetryPolicy policy;
    policy.SetMaxRetry(2);
    runtime->SetRetryPolicy(policy);

    // 创建作业并设置为 RUNNING
    std::vector<std::string> payloads = {R"({"freq":100.0})"};
    dcp::v1::SubmitJobResponse submitResp;
    runtime->CreateJob("req-012", payloads, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    runtime->QueryJob(submitResp.job_id(), &queryResp);
    std::string taskId = queryResp.tasks(0).task_id();
    runtime->SetTaskRunning(taskId);

    // 连续上报失败，直到达到最大重试次数
    for (int i = 0; i < 3; ++i) {
        dcp::v1::ReportResultRequest reportRequest;
        reportRequest.set_task_id(taskId);
        reportRequest.set_success(false);
        reportRequest.set_message("attempt " + std::to_string(i));

        dcp::v1::ReportResultResponse reportResponse;
        runtime->ReportTaskResult(reportRequest, &reportResponse);

        if (i < 2) {
            // 前两次应该重试
            EXPECT_EQ(reportResponse.code(), 0);
            runtime->SetTaskRunning(taskId);  // 重新设置为 RUNNING
        }
    }

    // 验证最终状态为 FAILED
    dcp::v1::QueryJobResponse queryResp2;
    runtime->QueryJob(submitResp.job_id(), &queryResp2);
    EXPECT_EQ(queryResp2.status(), "FAILED");
}

}  // namespace dcp

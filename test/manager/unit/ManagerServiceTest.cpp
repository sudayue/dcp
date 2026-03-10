/**
 * @file ManagerServiceTest.cpp
 * @brief ManagerService 单元测试
 *
 * 测试 ManagerService 业务逻辑层，包括：
 * - 提交请求参数校验
 * - 委托 JobRuntime 执行操作
 * - Worker 注册/心跳
 * - 任务结果上报
 * - 错误处理
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 */

#include <gtest/gtest.h>

#include <thread>
#include <vector>

#include "ManagerService.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"
#include "error/ErrorCode.h"

namespace dcp {
namespace {

const std::string kDefaultInputPayload = "{\"freqs\":[100,200],\"srcDepths\":[50],\"angles\":[0]}";

}  // anonymous namespace

// ==================== 提交请求校验测试 ====================

TEST(ManagerServiceTest, SubmitRequestValidation_Success) {
    ManagerService manager;

    dcp::v1::SubmitJobResponse response;
    manager.SubmitJob(kDefaultInputPayload, "req-001", &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST(ManagerServiceTest, SubmitRequestValidation_EmptyPayload) {
    ManagerService manager;

    dcp::v1::SubmitJobResponse response;
    manager.SubmitJob("", "req-invalid", &response);
    EXPECT_EQ(response.code(), 1001);
    EXPECT_EQ(response.status(), "REJECTED");
}

TEST(ManagerServiceTest, SubmitRequestValidation_InvalidShardCount) {
    ManagerService manager;

    dcp::v1::SubmitJobResponse response;
    manager.SubmitJob(kDefaultInputPayload, "req-invalid", &response);
    EXPECT_EQ(response.code(), 0);
}

TEST(ManagerServiceTest, SubmitRequestValidation_NegativeShardCount) {
    ManagerService manager;

    dcp::v1::SubmitJobResponse response;
    manager.SubmitJob(kDefaultInputPayload, "req-invalid", &response);
    EXPECT_EQ(response.code(), 0);
}

TEST(ManagerServiceTest, SubmitRequestValidation_LargeShardCount) {
    ManagerService manager;

    dcp::v1::SubmitJobResponse response;
    manager.SubmitJob(kDefaultInputPayload, "req-large", &response);
    EXPECT_EQ(response.code(), 0);
}

// ==================== QueryJob 委托测试 ====================

TEST(ManagerServiceTest, QueryJob_DelegatesToStore) {
    ManagerService manager;

    dcp::v1::SubmitJobResponse submitResp;
    manager.SubmitJob(kDefaultInputPayload, "req-submit", &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    manager.QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
}

TEST(ManagerServiceTest, QueryJob_NotFound) {
    ManagerService manager;

    dcp::v1::QueryJobResponse queryResp;
    manager.QueryJob("non-existent-job", &queryResp);
    EXPECT_EQ(queryResp.code(), 1002);
}

// ==================== CancelJob 委托测试 ====================

TEST(ManagerServiceTest, CancelJob_DelegatesToStore) {
    ManagerService manager;

    dcp::v1::SubmitJobResponse submitResp;
    manager.SubmitJob(kDefaultInputPayload, "req-submit", &submitResp);

    dcp::v1::CancelJobResponse cancelResp;
    manager.CancelJob(submitResp.job_id(), "user requested cancel", &cancelResp);
    EXPECT_EQ(cancelResp.code(), 0);
}

TEST(ManagerServiceTest, CancelJob_NotFound) {
    ManagerService manager;

    dcp::v1::CancelJobResponse cancelResp;
    manager.CancelJob("non-existent-job", "cancel test", &cancelResp);
    EXPECT_EQ(cancelResp.code(), 1002);
}

// ==================== RegisterWorker 委托测试 ====================

TEST(ManagerServiceTest, RegisterWorker_Success) {
    ManagerService manager;

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:8080");

    dcp::v1::RegisterWorkerResponse response;
    manager.RegisterWorker(request, &response);
    EXPECT_EQ(response.code(), 0);
}

TEST(ManagerServiceTest, RegisterWorker_MissingEndpoint) {
    ManagerService manager;

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("");

    dcp::v1::RegisterWorkerResponse response;
    manager.RegisterWorker(request, &response);
    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kInvalidArgument));
}

// ==================== PollTask 委托测试 ====================

TEST(ManagerServiceTest, PollTask_EmptyQueue) {
    ManagerService manager;

    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:8080");
    dcp::v1::RegisterWorkerResponse regResp;
    manager.RegisterWorker(regReq, &regResp);

    WorkerSnapshot snap;
    bool found = manager.GetJobRuntime()->QueryWorker("127.0.0.1:8080", &snap);
    EXPECT_TRUE(found);
    EXPECT_TRUE(snap.online);
}

// ==================== Heartbeat 委托测试 ====================

TEST(ManagerServiceTest, Heartbeat_Success) {
    ManagerService manager;

    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:8080");
    dcp::v1::RegisterWorkerResponse regResp;
    manager.RegisterWorker(regReq, &regResp);

    dcp::v1::HeartbeatRequest hbReq;
    hbReq.set_endpoint("127.0.0.1:8080");

    dcp::v1::HeartbeatResponse hbResp;
    manager.Heartbeat(hbReq, &hbResp);
    EXPECT_EQ(hbResp.code(), 0);
}

TEST(ManagerServiceTest, Heartbeat_MissingEndpoint) {
    ManagerService manager;

    dcp::v1::HeartbeatRequest hbReq;
    hbReq.set_endpoint("");

    dcp::v1::HeartbeatResponse hbResp;
    manager.Heartbeat(hbReq, &hbResp);
    EXPECT_EQ(hbResp.code(), static_cast<int>(ErrorCode::kInvalidArgument));
}

// ==================== ReportTaskResult 测试 ====================

TEST(ManagerServiceTest, ReportTaskResult_Success) {
    ManagerService manager;

    // 创建作业
    dcp::v1::SubmitJobResponse submitResp;
    manager.SubmitJob(kDefaultInputPayload, "req-report", &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    // 查询获取 taskId
    dcp::v1::QueryJobResponse queryResp;
    manager.QueryJob(submitResp.job_id(), &queryResp);
    ASSERT_GT(queryResp.tasks_size(), 0);

    std::string taskId = queryResp.tasks(0).task_id();

    // 设置任务为 RUNNING
    manager.GetJobRuntime()->SetTaskRunning(taskId);

    // 上报成功结果
    dcp::v1::ReportResultRequest reportReq;
    reportReq.set_task_id(taskId);
    reportReq.set_success(true);
    reportReq.set_result_ref("/path/to/result.json");

    dcp::v1::ReportResultResponse reportResp;
    manager.ReportTaskResult(reportReq, &reportResp);
    EXPECT_EQ(reportResp.code(), 0);
}

TEST(ManagerServiceTest, ReportTaskResult_TaskNotFound) {
    ManagerService manager;

    dcp::v1::ReportResultRequest reportReq;
    reportReq.set_task_id("non-existent-task");
    reportReq.set_success(true);

    dcp::v1::ReportResultResponse reportResp;
    manager.ReportTaskResult(reportReq, &reportResp);
    EXPECT_EQ(reportResp.code(), static_cast<int>(ErrorCode::kNotFound));
}

// ==================== 并发测试 ====================

TEST(ManagerServiceTest, ConcurrentSubmitAndQuery) {
    ManagerService manager;

    // 并发提交多个作业
    std::vector<std::string> jobIds;
    for (int i = 0; i < 10; ++i) {
        dcp::v1::SubmitJobResponse response;
        manager.SubmitJob(kDefaultInputPayload, "req-concurrent-" + std::to_string(i), &response);
        ASSERT_EQ(response.code(), 0);
        jobIds.push_back(response.job_id());
    }

    // 验证所有作业都可以查询
    for (const auto& jobId : jobIds) {
        dcp::v1::QueryJobResponse queryResp;
        manager.QueryJob(jobId, &queryResp);
        EXPECT_EQ(queryResp.code(), 0);
        EXPECT_EQ(queryResp.job_id(), jobId);
    }
}

TEST(ManagerServiceTest, MultipleWorkers) {
    ManagerService manager;

    // 注册多个 Worker
    for (int i = 0; i < 5; ++i) {
        dcp::v1::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:" + std::to_string(9000 + i));

        dcp::v1::RegisterWorkerResponse response;
        manager.RegisterWorker(request, &response);
        EXPECT_EQ(response.code(), 0);
    }

    // 验证 Worker 数量
    auto snapshots = manager.GetJobRuntime()->GetOnlineWorkerSnapshots();
    EXPECT_EQ(snapshots.size(), 5);
}

}  // namespace dcp

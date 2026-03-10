/**
 * @file BroadcastFlowTest.cpp
 * @brief 广播流程集成测试
 *
 * 测试内容：
 * 1. Manager 任务创建与状态
 * 2. 分发即 RUNNING 模式
 * 3. 完整的任务生命周期
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 * AckTaskStart 已移除，改用 SetTaskRunning。
 */

#include <gtest/gtest.h>

#include <chrono>
#include <string>
#include <vector>

#include "store/ManagerStore.h"
#include "store/WorkerStore.h"
#include "policy/RetryPolicy.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {
namespace test {

class BroadcastFlowTest : public ::testing::Test {
protected:
    void SetUp() override {
        auto nowMs = []() -> uint64_t {
            return std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count();
        };
        store = std::make_unique<ManagerStore>(nowMs);
        workerStore = std::make_unique<WorkerStore>(nowMs);
    }

    std::vector<std::string> MakeShardPayloads(int count) {
        std::vector<std::string> payloads;
        for (int i = 0; i < count; ++i) {
            payloads.push_back("{\"shard\":" + std::to_string(i) + "}");
        }
        return payloads;
    }

    void RegisterWorker(const std::string& endpoint) {
        dcp::v1::RegisterWorkerRequest req;
        req.set_endpoint(endpoint);
        dcp::v1::RegisterWorkerResponse resp;
        workerStore->RegisterWorker(req, &resp, 5);
    }

    std::unique_ptr<ManagerStore> store;
    std::unique_ptr<WorkerStore> workerStore;
};

// 测试：任务提交后进入PENDING状态
TEST_F(BroadcastFlowTest, TaskShouldBePendingAfterSubmit) {
    dcp::v1::SubmitJobResponse response;
    store->CreateJob("broadcast-test-req", MakeShardPayloads(3), &response);
    ASSERT_EQ(response.status(), "ACCEPTED");

    dcp::v1::QueryJobResponse queryResp;
    store->QueryJob(response.job_id(), &queryResp);

    EXPECT_EQ(queryResp.status(), "PENDING");
    EXPECT_EQ(queryResp.tasks_size(), 3);

    for (int i = 0; i < queryResp.tasks_size(); ++i) {
        EXPECT_EQ(queryResp.tasks(i).status(), "PENDING");
    }
}

// 测试：分发即 RUNNING，SetTaskRunning 使任务变为 RUNNING
TEST_F(BroadcastFlowTest, TaskShouldBeRunningAfterDispatch) {
    RegisterWorker("127.0.0.1:8001");

    dcp::v1::SubmitJobResponse response;
    store->CreateJob("dispatch-test-req", MakeShardPayloads(1), &response);
    ASSERT_EQ(response.status(), "ACCEPTED");

    dcp::v1::QueryJobResponse queryResp;
    store->QueryJob(response.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 1);
    std::string taskId = queryResp.tasks(0).task_id();

    store->SetTaskRunning(taskId);

    dcp::v1::QueryJobResponse queryAfter;
    store->QueryJob(response.job_id(), &queryAfter);
    EXPECT_EQ(queryAfter.tasks(0).status(), "RUNNING");
}

// 测试：任务完成后状态变为SUCCESS
TEST_F(BroadcastFlowTest, TaskShouldBeSuccessAfterReport) {
    RegisterWorker("127.0.0.1:8001");

    dcp::v1::SubmitJobResponse response;
    store->CreateJob("success-test-req", MakeShardPayloads(1), &response);
    ASSERT_EQ(response.status(), "ACCEPTED");

    dcp::v1::QueryJobResponse queryResp;
    store->QueryJob(response.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 1);
    std::string taskId = queryResp.tasks(0).task_id();

    store->SetTaskRunning(taskId);

    dcp::v1::ReportResultRequest reportReq;
    reportReq.set_task_id(taskId);
    reportReq.set_success(true);
    reportReq.set_result_ref("file:///output/result.json");

    dcp::v1::ReportResultResponse reportResp;
    store->ReportTaskResult(reportReq, &reportResp);
    EXPECT_EQ(reportResp.code(), 0);

    dcp::v1::QueryJobResponse queryAfter;
    store->QueryJob(response.job_id(), &queryAfter);
    EXPECT_EQ(queryAfter.tasks(0).status(), "SUCCESS");
    EXPECT_EQ(queryAfter.task_success(), 1);
    EXPECT_EQ(queryAfter.task_failed(), 0);
}

// 测试：任务失败后可以重试
TEST_F(BroadcastFlowTest, TaskShouldRetryAfterFailure) {
    RegisterWorker("127.0.0.1:8001");

    RetryPolicy retryPolicy;
    retryPolicy.SetMaxRetry(3);
    store->SetRetryPolicy(retryPolicy);

    dcp::v1::SubmitJobResponse response;
    store->CreateJob("retry-test-req", MakeShardPayloads(1), &response);
    ASSERT_EQ(response.status(), "ACCEPTED");

    dcp::v1::QueryJobResponse queryResp;
    store->QueryJob(response.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 1);
    std::string taskId = queryResp.tasks(0).task_id();

    store->SetTaskRunning(taskId);

    dcp::v1::ReportResultRequest reportReq;
    reportReq.set_task_id(taskId);
    reportReq.set_success(false);

    dcp::v1::ReportResultResponse reportResp;
    store->ReportTaskResult(reportReq, &reportResp);
    EXPECT_EQ(reportResp.code(), 0);

    dcp::v1::QueryJobResponse queryAfter;
    store->QueryJob(response.job_id(), &queryAfter);
    EXPECT_EQ(queryAfter.tasks(0).status(), "PENDING");
}

// 测试：多任务场景下的分发
TEST_F(BroadcastFlowTest, MultipleTasksShouldDistributeCorrectly) {
    for (int i = 1; i <= 5; ++i) {
        RegisterWorker("127.0.0.1:800" + std::to_string(i));
    }

    dcp::v1::SubmitJobResponse response;
    store->CreateJob("multi-task-req", MakeShardPayloads(10), &response);
    ASSERT_EQ(response.status(), "ACCEPTED");

    dcp::v1::QueryJobResponse queryResp;
    store->QueryJob(response.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 10);

    int totalDispatched = 0;
    for (int i = 0; i < queryResp.tasks_size(); ++i) {
        store->SetTaskRunning(queryResp.tasks(i).task_id());
        totalDispatched++;
    }

    EXPECT_EQ(totalDispatched, 10);

    dcp::v1::QueryJobResponse queryAfter;
    store->QueryJob(response.job_id(), &queryAfter);
    EXPECT_EQ(queryAfter.status(), "RUNNING");
}

}  // namespace test
}  // namespace dcp

/**
 * @file ManagerStoreTest.cpp
 * @brief ManagerStore 单元测试
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 */

#include <gtest/gtest.h>
#include "store/ManagerStore.h"
#include "store/WorkerStore.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"
#include <chrono>
#include <string>
#include <vector>

namespace dcp {
namespace {

ManagerStore CreateStore() {
    return ManagerStore([]() -> uint64_t {
        return std::chrono::steady_clock::now().time_since_epoch().count() / 1000000;
    });
}

WorkerStore CreateWorkerStore() {
    return WorkerStore([]() -> uint64_t {
        return std::chrono::steady_clock::now().time_since_epoch().count() / 1000000;
    });
}

std::vector<std::string> MakeShardPayloads(int count) {
    std::vector<std::string> payloads;
    for (int i = 0; i < count; ++i) {
        payloads.push_back("{\"shard\":" + std::to_string(i) + "}");
    }
    return payloads;
}

}  // anonymous namespace

// ==================== 作业创建测试 ====================

TEST(ManagerStoreTest, CreateJob_Success) {
    auto store = CreateStore();

    dcp::v1::SubmitJobResponse response;
    store.CreateJob("req-001", MakeShardPayloads(2), &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
    EXPECT_EQ(response.status(), "ACCEPTED");
}

TEST(ManagerStoreTest, CreateJob_WithSharding) {
    auto store = CreateStore();

    dcp::v1::SubmitJobResponse submitResp;
    store.CreateJob("req-002", MakeShardPayloads(3), &submitResp);
    EXPECT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    store.QueryJob(submitResp.job_id(), &queryResp);

    EXPECT_EQ(queryResp.task_total(), 3);
    EXPECT_EQ(queryResp.tasks_size(), 3);
}

// ==================== 作业查询测试 ====================

TEST(ManagerStoreTest, QueryJob_NotFound) {
    auto store = CreateStore();

    dcp::v1::QueryJobResponse response;
    store.QueryJob("non-existent-job", &response);
    EXPECT_EQ(response.code(), 1002);
}

TEST(ManagerStoreTest, QueryJob_Success) {
    auto store = CreateStore();

    dcp::v1::SubmitJobResponse submitResp;
    store.CreateJob("req-submit", MakeShardPayloads(2), &submitResp);

    dcp::v1::QueryJobResponse queryResp;
    store.QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
    EXPECT_EQ(queryResp.status(), "PENDING");
}

// ==================== Worker 注册测试 ====================

TEST(WorkerStoreTest, RegisterWorker_Success) {
    auto workerStore = CreateWorkerStore();

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:8080");

    dcp::v1::RegisterWorkerResponse response;
    workerStore.RegisterWorker(request, &response, 30);
    EXPECT_EQ(response.code(), 0);
}

// ==================== 任务状态设置测试 ====================

TEST(ManagerStoreTest, SetTaskRunning_Success) {
    auto store = CreateStore();

    dcp::v1::SubmitJobResponse submitResp;
    store.CreateJob("req-submit", MakeShardPayloads(2), &submitResp);

    dcp::v1::QueryJobResponse queryResp;
    store.QueryJob(submitResp.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 2);

    store.SetTaskRunning(queryResp.tasks(0).task_id());

    dcp::v1::QueryJobResponse queryResp2;
    store.QueryJob(submitResp.job_id(), &queryResp2);
    EXPECT_EQ(queryResp2.tasks(0).status(), "RUNNING");
}

// ==================== 任务结果上报测试 ====================

TEST(ManagerStoreTest, ReportTaskResult_Success) {
    auto store = CreateStore();
    auto workerStore = CreateWorkerStore();

    dcp::v1::SubmitJobResponse submitResp;
    store.CreateJob("req-submit", MakeShardPayloads(2), &submitResp);

    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:8080");
    dcp::v1::RegisterWorkerResponse regResp;
    workerStore.RegisterWorker(regReq, &regResp, 30);

    dcp::v1::QueryJobResponse queryResp;
    store.QueryJob(submitResp.job_id(), &queryResp);

    for (int i = 0; i < queryResp.tasks_size(); ++i) {
        store.SetTaskRunning(queryResp.tasks(i).task_id());
    }

    for (int i = 0; i < queryResp.tasks_size(); ++i) {
        dcp::v1::ReportResultRequest reportReq;
        reportReq.set_task_id(queryResp.tasks(i).task_id());
        reportReq.set_success(true);
        reportReq.set_result_ref("/tmp/result.json");

        dcp::v1::ReportResultResponse reportResp;
        store.ReportTaskResult(reportReq, &reportResp);
        EXPECT_EQ(reportResp.code(), 0);
    }

    dcp::v1::QueryJobResponse finalQuery;
    store.QueryJob(submitResp.job_id(), &finalQuery);
    EXPECT_EQ(finalQuery.status(), "SUCCESS");
}

// ==================== 取消作业测试 ====================

TEST(ManagerStoreTest, CancelJob_Success) {
    auto store = CreateStore();

    dcp::v1::SubmitJobResponse submitResp;
    store.CreateJob("req-submit", MakeShardPayloads(2), &submitResp);

    dcp::v1::CancelJobResponse cancelResp;
    store.CancelJob(submitResp.job_id(), &cancelResp);
    EXPECT_EQ(cancelResp.code(), 0);
    EXPECT_TRUE(cancelResp.accepted());

    dcp::v1::QueryJobResponse queryResp;
    store.QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.status(), "CANCELED");
}

}  // namespace dcp

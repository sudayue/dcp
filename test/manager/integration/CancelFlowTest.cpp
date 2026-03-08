/**
 * @file CancelFlowTest.cpp
 * @brief 取消作业流程测试
 *
 * After SubmitJob, tasks are immediately dispatched and set to RUNNING.
 * Cancelling a RUNNING job sets tasks to CANCELING and the job to CANCELING.
 * Tasks transition to CANCELED when Worker confirms or lease expires.
 */

#include <gtest/gtest.h>
#include "ManagerService.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

const std::string kCancelTestPayload = "{\"freqs\":[100,200],\"srcDepths\":[50],\"angles\":[0]}";

ManagerService CreateCancelTestManager(std::function<uint64_t()> nowMsProvider) {
    ManagerService::Options options;
    options.storeType = "memory";
    return ManagerService(options, nowMsProvider);
}

}  // anonymous namespace

TEST(CancelFlowTest, CancelJob_AfterSubmit) {
    uint64_t nowMs = 1000;
    ManagerService manager = CreateCancelTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kCancelTestPayload, "req-cancel-1", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    // 任务立即分发，故作业为 RUNNING
    dcp::v1::QueryJobResponse queryResponse;
    manager.QueryJob(submitResponse.job_id(), &queryResponse);
    EXPECT_EQ(queryResponse.status(), "RUNNING");

    dcp::v1::CancelJobResponse cancelResponse;
    manager.CancelJob(submitResponse.job_id(), "user cancel", &cancelResponse);
    EXPECT_EQ(cancelResponse.code(), 0);
    EXPECT_TRUE(cancelResponse.accepted());

    // RUNNING tasks become CANCELING, job becomes CANCELING
    dcp::v1::QueryJobResponse queryAfterCancel;
    manager.QueryJob(submitResponse.job_id(), &queryAfterCancel);
    EXPECT_TRUE(queryAfterCancel.status() == "CANCELING" ||
                queryAfterCancel.status() == "CANCELED");
}

TEST(CancelFlowTest, CancelRunningJob) {
    uint64_t nowMs = 2000;
    ManagerService manager = CreateCancelTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kCancelTestPayload, "req-cancel-running", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResponse;
    manager.CancelJob(submitResponse.job_id(), "cancel running", &cancelResponse);
    EXPECT_EQ(cancelResponse.code(), 0);
    EXPECT_TRUE(cancelResponse.accepted());

    dcp::v1::QueryJobResponse queryAfterCancel;
    manager.QueryJob(submitResponse.job_id(), &queryAfterCancel);
    EXPECT_TRUE(queryAfterCancel.status() == "CANCELING" ||
                queryAfterCancel.status() == "CANCELED");
}

TEST(CancelFlowTest, CancelCompletedJob_Error) {
    uint64_t nowMs = 3000;
    ManagerService manager = CreateCancelTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kCancelTestPayload, "req-cancel-completed", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    manager.QueryJob(submitResponse.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 2);

    for (int i = 0; i < queryResp.tasks_size(); ++i) {
        dcp::v1::ReportResultRequest reportRequest;
        reportRequest.set_task_id(queryResp.tasks(i).task_id());
        reportRequest.set_success(true);
        reportRequest.set_result_ref("/tmp/result.json");
        dcp::v1::ReportResultResponse reportResp;
        manager.ReportTaskResult(reportRequest, &reportResp);
    }

    dcp::v1::QueryJobResponse queryCompleted;
    manager.QueryJob(submitResponse.job_id(), &queryCompleted);
    EXPECT_EQ(queryCompleted.status(), "SUCCESS");

    dcp::v1::CancelJobResponse cancelResponse;
    manager.CancelJob(submitResponse.job_id(), "cancel completed", &cancelResponse);
    EXPECT_NE(cancelResponse.code(), 0);
    EXPECT_FALSE(cancelResponse.accepted());
}

TEST(CancelFlowTest, CancelJob_Twice) {
    uint64_t nowMs = 4000;
    ManagerService manager = CreateCancelTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kCancelTestPayload, "req-cancel-twice", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancel1;
    manager.CancelJob(submitResponse.job_id(), "first", &cancel1);
    EXPECT_EQ(cancel1.code(), 0);
    EXPECT_TRUE(cancel1.accepted());

    // 第二次取消：作业为 CANCELING。剩余 CANCELING 任务不再匹配可取消状态（非 PENDING/RUNNING），
    // 故 canceled_task_count 与 running_task_count 均为 0。取消仍"成功"因为作业尚未进入终态
    dcp::v1::CancelJobResponse cancel2;
    manager.CancelJob(submitResponse.job_id(), "second", &cancel2);
    // 第二次取消仍应被接受（作业为 CANCELING，非终态）
    EXPECT_EQ(cancel2.code(), 0);
}

TEST(CancelFlowTest, CancelJob_NotFound) {
    uint64_t nowMs = 5000;
    ManagerService manager = CreateCancelTestManager([&nowMs]() { return nowMs; });

    dcp::v1::CancelJobResponse cancelResponse;
    manager.CancelJob("nonexistentjobid123", "cancel non-existent", &cancelResponse);
    EXPECT_EQ(cancelResponse.code(), 1002);
    EXPECT_FALSE(cancelResponse.accepted());
}

TEST(CancelFlowTest, CancelJob_TaskStatusTransition) {
    uint64_t nowMs = 6000;
    ManagerService manager = CreateCancelTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kCancelTestPayload, "req-cancel-status", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    manager.CancelJob(submitResponse.job_id(), "cancel for status test", &cancelResp);

    dcp::v1::QueryJobResponse queryAfterCancel;
    manager.QueryJob(submitResponse.job_id(), &queryAfterCancel);

    for (int i = 0; i < queryAfterCancel.tasks_size(); ++i) {
        const auto& taskStatus = queryAfterCancel.tasks(i).status();
        EXPECT_TRUE(taskStatus == "CANCELED" || taskStatus == "CANCELING");
    }
}

TEST(CancelFlowTest, CancelJob_NoMoreTaskCompetition) {
    uint64_t nowMs = 7000;
    ManagerService manager = CreateCancelTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kCancelTestPayload, "req-cancel-nopoll", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    manager.CancelJob(submitResponse.job_id(), "cancel to stop dispatching", &cancelResp);

    dcp::v1::QueryJobResponse verifyResp;
    manager.QueryJob(submitResponse.job_id(), &verifyResp);
    for (int i = 0; i < verifyResp.tasks_size(); ++i) {
        const auto& taskStatus = verifyResp.tasks(i).status();
        EXPECT_TRUE(taskStatus == "CANCELED" || taskStatus == "CANCELING");
    }
}

TEST(CancelFlowTest, CancelJob_Statistics) {
    uint64_t nowMs = 8000;
    ManagerService manager = CreateCancelTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kCancelTestPayload, "req-cancel-stats", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    manager.CancelJob(submitResponse.job_id(), "cancel for stats", &cancelResp);

    dcp::v1::QueryJobResponse queryResponse;
    manager.QueryJob(submitResponse.job_id(), &queryResponse);

    EXPECT_EQ(queryResponse.task_total(), 2);
    // 提交后任务为 RUNNING，取消使其变为 CANCELING
    EXPECT_TRUE(queryResponse.status() == "CANCELING" ||
                queryResponse.status() == "CANCELED");
}

}  // namespace dcp

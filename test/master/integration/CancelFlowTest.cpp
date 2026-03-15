/**
 * @file CancelFlowTest.cpp
 * @brief 取消作业流程测试
 *
 * After SubmitJob, tasks are immediately dispatched and set to RUNNING.
 * Cancelling a RUNNING job sets tasks to CANCELING and the job to CANCELING.
 * Tasks transition to CANCELED when Worker confirms.
 */

#include <gtest/gtest.h>
#include "service/MasterServiceImpl.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

const std::string kCancelTestPayload = "{\"shardBy\":[\"freqs\"],\"freqs\":[100,200],\"srcDepths\":[50],\"angles\":[0]}";
static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

}  // anonymous namespace

TEST(CancelFlowTest, CancelJob_AfterSubmit) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    // 任务立即分发，故作业为 RUNNING
    dcp::v1::QueryJobResponse queryResponse;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResponse);
    EXPECT_EQ(queryResponse.status(), "RUNNING");

    dcp::v1::CancelJobResponse cancelResponse;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancelResponse);
    EXPECT_EQ(cancelResponse.code(), 0);
    EXPECT_TRUE(cancelResponse.accepted());

    // RUNNING tasks become CANCELING, job becomes CANCELING
    dcp::v1::QueryJobResponse queryAfterCancel;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryAfterCancel);
    EXPECT_TRUE(queryAfterCancel.status() == "CANCELING" ||
                queryAfterCancel.status() == "CANCELED");
}

TEST(CancelFlowTest, CancelRunningJob) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResponse;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancelResponse);
    EXPECT_EQ(cancelResponse.code(), 0);
    EXPECT_TRUE(cancelResponse.accepted());

    dcp::v1::QueryJobResponse queryAfterCancel;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryAfterCancel);
    EXPECT_TRUE(queryAfterCancel.status() == "CANCELING" ||
                queryAfterCancel.status() == "CANCELED");
}

TEST(CancelFlowTest, CancelCompletedJob_Error) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResp);
    ASSERT_EQ(queryResp.tasks_size(), 2);

    for (int i = 0; i < queryResp.tasks_size(); ++i) {
        master.GetJobRuntime()->CompleteTask(
            queryResp.tasks(i).task_id(), true, "/tmp/result.json", "ok");
    }

    dcp::v1::QueryJobResponse queryCompleted;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryCompleted);
    EXPECT_EQ(queryCompleted.status(), "SUCCESS");

    dcp::v1::CancelJobResponse cancelResponse;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancelResponse);
    EXPECT_NE(cancelResponse.code(), 0);
    EXPECT_FALSE(cancelResponse.accepted());
}

TEST(CancelFlowTest, CancelJob_Twice) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancel1;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancel1);
    EXPECT_EQ(cancel1.code(), 0);
    EXPECT_TRUE(cancel1.accepted());

    // 第二次取消：作业为 CANCELING。剩余 CANCELING 任务不再匹配可取消状态（非 PENDING/RUNNING），
    // 故 canceled_task_count 与 running_task_count 均为 0。取消仍"成功"因为作业尚未进入终态
    dcp::v1::CancelJobResponse cancel2;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancel2);
    // 第二次取消仍应被接受（作业为 CANCELING，非终态）
    EXPECT_EQ(cancel2.code(), 0);
}

TEST(CancelFlowTest, CancelJob_NotFound) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::CancelJobResponse cancelResponse;
    master.GetJobRuntime()->CancelJob("nonexistentjobid123", &cancelResponse);
    EXPECT_EQ(cancelResponse.code(), 1002);
    EXPECT_FALSE(cancelResponse.accepted());
}

TEST(CancelFlowTest, CancelJob_TaskStatusTransition) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancelResp);

    dcp::v1::QueryJobResponse queryAfterCancel;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryAfterCancel);

    for (int i = 0; i < queryAfterCancel.tasks_size(); ++i) {
        const auto& taskStatus = queryAfterCancel.tasks(i).status();
        EXPECT_TRUE(taskStatus == "CANCELED" || taskStatus == "CANCELING");
    }
}

TEST(CancelFlowTest, CancelJob_NoMoreTaskCompetition) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancelResp);

    dcp::v1::QueryJobResponse verifyResp;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &verifyResp);
    for (int i = 0; i < verifyResp.tasks_size(); ++i) {
        const auto& taskStatus = verifyResp.tasks(i).status();
        EXPECT_TRUE(taskStatus == "CANCELED" || taskStatus == "CANCELING");
    }
}

TEST(CancelFlowTest, CancelJob_Statistics) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancelResp);

    dcp::v1::QueryJobResponse queryResponse;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResponse);

    EXPECT_EQ(queryResponse.task_total(), 2);
    // 提交后任务为 RUNNING，取消使其变为 CANCELING
    EXPECT_TRUE(queryResponse.status() == "CANCELING" ||
                queryResponse.status() == "CANCELED");
}

}  // namespace dcp

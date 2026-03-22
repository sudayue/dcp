/**
 * @file CancelFlowTest.cpp
 * @brief 取消作业流程测试
 *
 * After SubmitJob, tasks are immediately dispatched and set to RUNNING.
 * Cancelling a RUNNING job sets tasks to CANCELING and the job to CANCELING.
 * Tasks transition to CANCELED when Worker confirms.
 */

#include <gtest/gtest.h>
#include <filesystem>

#include "service/MasterServiceImpl.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

const std::string kCancelTestPayload = R"({"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";
static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

std::string GetTestWorkersListPath() {
    return (std::filesystem::temp_directory_path() / "dcp_cancel_flow_test_workers.list").string();
}

}  // anonymous namespace

TEST(CancelFlowTest, CancelJob_AfterSubmit) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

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
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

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
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResp);
    // 单任务模式：每个 job 创建一个 task
    ASSERT_EQ(queryResp.tasks_size(), 1);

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
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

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
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    dcp::v1::CancelJobResponse cancelResponse;
    master.GetJobRuntime()->CancelJob("nonexistentjobid123", &cancelResponse);
    EXPECT_EQ(cancelResponse.code(), 1002);
    EXPECT_FALSE(cancelResponse.accepted());
}

TEST(CancelFlowTest, CancelJob_TaskStatusTransition) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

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
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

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
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kCancelTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::CancelJobResponse cancelResp;
    master.GetJobRuntime()->CancelJob(submitResponse.job_id(), &cancelResp);

    dcp::v1::QueryJobResponse queryResponse;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResponse);

    // 单任务模式：每个 job 创建一个 task
    EXPECT_EQ(queryResponse.task_total(), 1);
    // 提交后任务为 RUNNING，取消使其变为 CANCELING
    EXPECT_TRUE(queryResponse.status() == "CANCELING" ||
                queryResponse.status() == "CANCELED");
}

}  // namespace dcp

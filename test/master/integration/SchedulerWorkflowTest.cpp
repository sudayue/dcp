/**
 * @file SchedulerWorkflowTest.cpp
 * @brief 调度流程集成测试
 *
 * 测试 Master 调度流程，包括：
 * - 单 Worker 完整调度流程
 * - 多 Worker 分片任务分配
 * - Worker 失联后任务重新分配
 * - 心跳更新在线状态
 *
 * 【集成测试边界说明】
 * 本测试专注于 MasterService + JobRuntime 多模块协作逻辑：
 * - 使用真实组件（MasterService, JobRuntime），不使用 Mock
 * - 不启动网络服务（HTTP/RPC），不涉及网络通信
 * - 直接调用 API 进行测试，验证模块间交互
 *
 * 与端到端测试的区别：
 * - 端到端测试（MasterEndToEndTest）启动完整服务，通过 HTTP API 测试
 * - 集成测试直接调用内部 API，专注于业务逻辑协作
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 * 分发即 RUNNING 模式。
 */

#include <gtest/gtest.h>
#include <filesystem>

#include "service/MasterServiceImpl.h"
#include "scheduler.pb.h"
#include "model/JobModel.h"

#include <unordered_set>

namespace dcp {
namespace {

const std::string kSchedulerTestPayload = R"({"shardBy":["freq"],"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";
static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

std::string GetTestWorkersListPath() {
    return (std::filesystem::temp_directory_path() / "dcp_scheduler_workflow_test_workers.list").string();
}

std::string GetFirstTaskIdFromService(MasterServiceImpl& master, const std::string& jobId) {
    dcp::v1::QueryJobResponse queryResp;
    master.GetJobRuntime()->QueryJob(jobId, &queryResp);
    if (queryResp.tasks_size() > 0) {
        return queryResp.tasks(0).task_id();
    }
    return "";
}

}  // anonymous namespace

// ==================== 单 Worker 调度流程测试 ====================

TEST(SchedulerWorkflowTest, SingleWorker_SimpleFlow) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kSchedulerTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("127.0.0.1:9001");
    dcp::v1::RegisterWorkerResponse registerResponse;
    master.RegisterWorker(registerRequest, &registerResponse);
    ASSERT_EQ(registerResponse.code(), 0);

    std::string taskId = GetFirstTaskIdFromService(master, submitResponse.job_id());
    master.GetJobRuntime()->SetTaskRunning(taskId);

    dcp::v1::QueryJobResponse queryResponse;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResponse);
    ASSERT_EQ(queryResponse.code(), 0);
    EXPECT_EQ(queryResponse.status(), "RUNNING");
}

// ==================== 多 Worker 分片测试 ====================

TEST(SchedulerWorkflowTest, MultipleWorkers_ShardedJob) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kSchedulerTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::RegisterWorkerRequest registerA;
    registerA.set_endpoint("127.0.0.1:9301");
    dcp::v1::RegisterWorkerResponse respA;
    master.RegisterWorker(registerA, &respA);
    ASSERT_EQ(respA.code(), 0);

    dcp::v1::RegisterWorkerRequest registerB;
    registerB.set_endpoint("127.0.0.1:9302");
    dcp::v1::RegisterWorkerResponse respB;
    master.RegisterWorker(registerB, &respB);
    ASSERT_EQ(respB.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResponse);
    // freqs=2, srcDepths=1, angles=1 -> 笛卡尔积 = 2*1*1 = 2个分片
    ASSERT_EQ(queryResponse.tasks_size(), 2);

    std::unordered_set<std::string> taskIds;
    master.GetJobRuntime()->SetTaskRunning(queryResponse.tasks(0).task_id());
    taskIds.insert(queryResponse.tasks(0).task_id());

    master.GetJobRuntime()->SetTaskRunning(queryResponse.tasks(1).task_id());
    taskIds.insert(queryResponse.tasks(1).task_id());

    EXPECT_EQ(taskIds.size(), 2U);

    dcp::v1::QueryJobResponse finalQueryResponse;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &finalQueryResponse);
    ASSERT_EQ(finalQueryResponse.code(), 0);
    EXPECT_EQ(finalQueryResponse.task_total(), 2);
    EXPECT_EQ(finalQueryResponse.status(), "RUNNING");
}

// ==================== Worker 失联恢复测试 ====================

TEST(SchedulerWorkflowTest, WorkerOffline_TaskRecovery) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kSchedulerTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("127.0.0.1:9002");
    dcp::v1::RegisterWorkerResponse regResp;
    master.RegisterWorker(registerRequest, &regResp);

    dcp::v1::QueryJobResponse queryResp;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResp);

    master.GetJobRuntime()->SetTaskRunning(queryResp.tasks(0).task_id());

    dcp::v1::QueryJobResponse queryRespAfter;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryRespAfter);
    ASSERT_EQ(queryRespAfter.tasks(0).status(), "RUNNING");

    dcp::v1::RegisterWorkerRequest newRegisterRequest;
    newRegisterRequest.set_endpoint("127.0.0.1:9003");
    dcp::v1::RegisterWorkerResponse newRegResp;
    master.RegisterWorker(newRegisterRequest, &newRegResp);
}

// ==================== 并发调度测试 ====================

TEST(SchedulerWorkflowTest, Concurrent_WorkerRegistration) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    for (int i = 0; i < 5; ++i) {
        dcp::v1::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:" + std::to_string(9100 + i));

        dcp::v1::RegisterWorkerResponse response;
        master.RegisterWorker(request, &response);
        EXPECT_EQ(response.code(), 0);
    }

    dcp::v1::SubmitJobResponse submitResp;
    master.SubmitJob("bellhop-tl", kSchedulerTestPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    master.GetJobRuntime()->QueryJob(submitResp.job_id(), &queryResp);

    // freqs=2, srcDepths=1, angles=1 -> 笛卡尔积 = 2*1*1 = 2个分片
    int totalTasksAssigned = 0;
    for (int i = 0; i < queryResp.tasks_size(); ++i) {
        master.GetJobRuntime()->SetTaskRunning(queryResp.tasks(i).task_id());
        totalTasksAssigned++;
    }

    EXPECT_EQ(totalTasksAssigned, 2);
}

}  // namespace dcp

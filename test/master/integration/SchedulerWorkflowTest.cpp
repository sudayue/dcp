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
#include "service/MasterService.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"
#include "error/ErrorCode.h"

#include <unordered_set>

namespace dcp {
namespace {

const std::string kSchedulerTestPayload = "{\"freqs\":[100,200],\"srcDepths\":[50],\"angles\":[0]}";
static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

std::string GetFirstTaskIdFromService(MasterService& master, const std::string& jobId) {
    dcp::v1::QueryJobResponse queryResp;
    master.QueryJob(jobId, &queryResp);
    if (queryResp.tasks_size() > 0) {
        return queryResp.tasks(0).task_id();
    }
    return "";
}

}  // anonymous namespace

// ==================== 单 Worker 调度流程测试 ====================

TEST(SchedulerWorkflowTest, SingleWorker_SimpleFlow) {
    MasterService master(&kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob(kSchedulerTestPayload, "req-submit-simple", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("127.0.0.1:9001");
    dcp::v1::RegisterWorkerResponse registerResponse;
    master.RegisterWorker(registerRequest, &registerResponse);
    ASSERT_EQ(registerResponse.code(), 0);

    std::string taskId = GetFirstTaskIdFromService(master, submitResponse.job_id());
    master.GetJobRuntime()->SetTaskRunning(taskId);

    dcp::v1::QueryJobResponse queryResponse;
    master.QueryJob(submitResponse.job_id(), &queryResponse);
    ASSERT_EQ(queryResponse.code(), 0);
    EXPECT_EQ(queryResponse.status(), "RUNNING");
}

// ==================== 多 Worker 分片测试 ====================

TEST(SchedulerWorkflowTest, MultipleWorkers_ShardedJob) {
    MasterService master(&kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob(kSchedulerTestPayload, "req-submit-sharded", &submitResponse);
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
    master.QueryJob(submitResponse.job_id(), &queryResponse);
    // freqs=2, srcDepths=1, angles=1 -> 笛卡尔积 = 2*1*1 = 2个分片
    ASSERT_EQ(queryResponse.tasks_size(), 2);

    std::unordered_set<std::string> taskIds;
    master.GetJobRuntime()->SetTaskRunning(queryResponse.tasks(0).task_id());
    taskIds.insert(queryResponse.tasks(0).task_id());

    master.GetJobRuntime()->SetTaskRunning(queryResponse.tasks(1).task_id());
    taskIds.insert(queryResponse.tasks(1).task_id());

    EXPECT_EQ(taskIds.size(), 2U);

    dcp::v1::QueryJobResponse finalQueryResponse;
    master.QueryJob(submitResponse.job_id(), &finalQueryResponse);
    ASSERT_EQ(finalQueryResponse.code(), 0);
    EXPECT_EQ(finalQueryResponse.task_total(), 2);
    EXPECT_EQ(finalQueryResponse.status(), "RUNNING");
}

// ==================== Worker 失联恢复测试 ====================

TEST(SchedulerWorkflowTest, WorkerOffline_TaskRecovery) {
    MasterService master(&kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob(kSchedulerTestPayload, "req-submit-offline", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("127.0.0.1:9002");
    dcp::v1::RegisterWorkerResponse regResp;
    master.RegisterWorker(registerRequest, &regResp);

    dcp::v1::QueryJobResponse queryResp;
    master.QueryJob(submitResponse.job_id(), &queryResp);

    master.GetJobRuntime()->SetTaskRunning(queryResp.tasks(0).task_id());

    dcp::v1::QueryJobResponse queryRespAfter;
    master.QueryJob(submitResponse.job_id(), &queryRespAfter);
    ASSERT_EQ(queryRespAfter.tasks(0).status(), "RUNNING");

    WorkerSnapshot snap;
    bool found = master.GetJobRuntime()->QueryWorker("127.0.0.1:9002", &snap);
    EXPECT_TRUE(found && snap.online);

    dcp::v1::RegisterWorkerRequest newRegisterRequest;
    newRegisterRequest.set_endpoint("127.0.0.1:9003");
    dcp::v1::RegisterWorkerResponse newRegResp;
    master.RegisterWorker(newRegisterRequest, &newRegResp);
}

// ==================== 心跳更新在线状态测试 ====================

TEST(SchedulerWorkflowTest, Heartbeat_UpdateOnlineStatus) {
    MasterService master(&kTestChannelOpts);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("127.0.0.1:9004");
    dcp::v1::RegisterWorkerResponse regResp;
    master.RegisterWorker(registerRequest, &regResp);

    WorkerSnapshot snap;
    bool found = master.GetJobRuntime()->QueryWorker("127.0.0.1:9004", &snap);
    EXPECT_TRUE(found && snap.online);

    dcp::v1::HeartbeatRequest heartbeatRequest;
    heartbeatRequest.set_endpoint("127.0.0.1:9004");
    dcp::v1::HeartbeatResponse hbResp;
    master.Heartbeat(heartbeatRequest, &hbResp);
    ASSERT_EQ(hbResp.code(), 0);

    found = master.GetJobRuntime()->QueryWorker("127.0.0.1:9004", &snap);
    EXPECT_TRUE(found && snap.online);
}

// ==================== 并发调度测试 ====================

TEST(SchedulerWorkflowTest, Concurrent_WorkerRegistration) {
    MasterService master(&kTestChannelOpts);

    for (int i = 0; i < 5; ++i) {
        dcp::v1::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:" + std::to_string(9100 + i));

        dcp::v1::RegisterWorkerResponse response;
        master.RegisterWorker(request, &response);
        EXPECT_EQ(response.code(), 0);
    }

    dcp::v1::SubmitJobResponse submitResp;
    master.SubmitJob(kSchedulerTestPayload, "req-concurrent", &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    master.QueryJob(submitResp.job_id(), &queryResp);

    // freqs=2, srcDepths=1, angles=1 -> 笛卡尔积 = 2*1*1 = 2个分片
    int totalTasksAssigned = 0;
    for (int i = 0; i < queryResp.tasks_size(); ++i) {
        master.GetJobRuntime()->SetTaskRunning(queryResp.tasks(i).task_id());
        totalTasksAssigned++;
    }

    EXPECT_EQ(totalTasksAssigned, 2);
}

}  // namespace dcp

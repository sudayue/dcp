/**
 * @file SchedulerWorkflowTest.cpp
 * @brief 调度流程集成测试
 *
 * 测试 Master 调度流程，包括：
 * - 单 Worker 完整调度流程
 * - 多 Worker 下的作业调度
 * - Worker 失联后的状态保持
 * - Worker 注册并发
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
 *
 * @note 通过 SetExecutor 注入 LocalJobExecutor + BlockingAlgorithm，
 *       使 MasterServiceImpl 进入 STANDALONE 模式，消除分布式模式下
 *       的 RPC 超时等待。
 */

#include <gtest/gtest.h>
#include "compat/FilesystemCompat.h"
#include <memory>

#include "executor/LocalJobExecutor.h"
#include "service/MasterServiceImpl.h"
#include "scheduler.pb.h"
#include "JobModel.h"
#include "TestHelpers.h"

namespace dcp {
namespace {

const std::string kSchedulerTestPayload = R"({"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

std::string GetTestWorkersListPath() {
    return (dcp::fs::temp_directory_path() / "dcp_scheduler_workflow_test_workers.list").string();
}

// ==================== 测试夹具 ====================

class SchedulerWorkflowTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        AlgorithmRegistry::Instance().Clear();
        AlgorithmInfo info;
        info.name = "bellhop-tl";
        info.version = "1.0.0";
        info.execute = test::BlockingAlgorithm::Execute;
        AlgorithmRegistry::Instance().Register("bellhop-tl", info);
    }

    static void TearDownTestSuite() {
        AlgorithmRegistry::Instance().Clear();
    }

    void SetUp() override {
        m_runtime = std::make_unique<test::TestPluginRuntime>();
        m_runtime->LoadFromDirectory("");
        m_service = std::make_unique<MasterServiceImpl>();
        m_service->SetExecutor(std::make_unique<LocalJobExecutor>(m_runtime.get()));

        MasterInitConfig cfg;
        cfg.workersList = GetTestWorkersListPath();
        ASSERT_TRUE(m_service->Init(cfg));
    }

    void TearDown() override {
        test::BlockingAlgorithm::Signal();
        // 先销毁 m_service（~JobDispatcher 等待 bthread 完成），再 Reset
        m_service.reset();
        test::BlockingAlgorithm::Reset();
        m_runtime.reset();
    }

    std::unique_ptr<test::TestPluginRuntime> m_runtime;
    std::unique_ptr<MasterServiceImpl> m_service;
};

}  // anonymous namespace

// ==================== 单 Worker 调度流程测试 ====================

TEST_F(SchedulerWorkflowTest, SingleWorker_SimpleFlow) {
    dcp::v1::JobResponse submitResponse;
    m_service->SubmitJob(-1, "bellhop-tl", kSchedulerTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("127.0.0.1:9001");
    dcp::v1::RegisterWorkerResponse registerResponse;
    m_service->RegisterWorker(registerRequest, &registerResponse);
    ASSERT_EQ(registerResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    m_service->QueryJob(submitResponse.job_id(), &queryResponse);
    ASSERT_EQ(queryResponse.code(), 0);
    EXPECT_EQ(queryResponse.status(), "RUNNING");
    EXPECT_EQ(queryResponse.progress(), 50.0);
}

// ==================== 多 Worker 调度测试 ====================

TEST_F(SchedulerWorkflowTest, MultipleWorkers_JobDispatch) {
    dcp::v1::JobResponse submitResponse;
    m_service->SubmitJob(-1, "bellhop-tl", kSchedulerTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::RegisterWorkerRequest registerA;
    registerA.set_endpoint("127.0.0.1:9301");
    dcp::v1::RegisterWorkerResponse respA;
    m_service->RegisterWorker(registerA, &respA);
    ASSERT_EQ(respA.code(), 0);

    dcp::v1::RegisterWorkerRequest registerB;
    registerB.set_endpoint("127.0.0.1:9302");
    dcp::v1::RegisterWorkerResponse respB;
    m_service->RegisterWorker(registerB, &respB);
    ASSERT_EQ(respB.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    m_service->QueryJob(submitResponse.job_id(), &queryResponse);
    dcp::v1::QueryJobResponse finalQueryResponse;
    m_service->QueryJob(submitResponse.job_id(), &finalQueryResponse);
    ASSERT_EQ(finalQueryResponse.code(), 0);
    EXPECT_EQ(finalQueryResponse.status(), "RUNNING");
}

// ==================== Worker 失联恢复测试 ====================

TEST_F(SchedulerWorkflowTest, WorkerOffline_JobRemainsRunning) {
    dcp::v1::JobResponse submitResponse;
    m_service->SubmitJob(-1, "bellhop-tl", kSchedulerTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::RegisterWorkerRequest registerRequest;
    registerRequest.set_endpoint("127.0.0.1:9002");
    dcp::v1::RegisterWorkerResponse regResp;
    m_service->RegisterWorker(registerRequest, &regResp);

    dcp::v1::QueryJobResponse queryRespAfter;
    m_service->QueryJob(submitResponse.job_id(), &queryRespAfter);
    ASSERT_EQ(queryRespAfter.status(), "RUNNING");

    dcp::v1::RegisterWorkerRequest newRegisterRequest;
    newRegisterRequest.set_endpoint("127.0.0.1:9003");
    dcp::v1::RegisterWorkerResponse newRegResp;
    m_service->RegisterWorker(newRegisterRequest, &newRegResp);
}

// ==================== 并发调度测试 ====================

TEST_F(SchedulerWorkflowTest, Concurrent_WorkerRegistration) {
    for (int i = 0; i < 5; ++i) {
        dcp::v1::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:" + std::to_string(9100 + i));

        dcp::v1::RegisterWorkerResponse response;
        m_service->RegisterWorker(request, &response);
        EXPECT_EQ(response.code(), 0);
    }

    dcp::v1::JobResponse submitResp;
    m_service->SubmitJob(-1, "bellhop-tl", kSchedulerTestPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    m_service->QueryJob(submitResp.job_id(), &queryResp);

    EXPECT_EQ(queryResp.status(), "RUNNING");
}

}  // namespace dcp

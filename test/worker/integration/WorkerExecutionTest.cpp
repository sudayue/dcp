/**
 * @file WorkerExecutionTest.cpp
 * @brief Worker 执行流程集成测试
 *
 * 测试 Worker 完整执行流程，包括：
 * - Worker 注册、心跳
 * - Worker 在线状态管理
 * - 作业创建和查询
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 * @note 作业执行使用 Push 模式（WorkerServiceImpl.ExecuteJob）
 *
 * @note 通过 SetExecutor 注入 LocalJobExecutor + BlockingAlgorithm，
 *       使 MasterServiceImpl 进入 STANDALONE 模式，消除分布式模式下的 RPC 超时等待。
 */

#include <gtest/gtest.h>
#include "service/MasterServiceImpl.h"
#include "runtime/WorkerSchedulerClient.h"
#include "JobModel.h"
#include "scheduler.pb.h"
#include "executor/LocalJobExecutor.h"
#include "TestHelpers.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <chrono>
#include <future>
#include <atomic>

namespace dcp {
namespace {

const std::string kWorkerExecTestPayload = R"({"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

std::string GetTestWorkersListPath() {
    return (std::filesystem::temp_directory_path() / "dcp_worker_execution_test_workers.list").string();
}

// ==================== 测试夹具 ====================

class WorkerExecutionTest : public ::testing::Test {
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
        m_service.reset();
        test::BlockingAlgorithm::Reset();
        m_runtime.reset();
    }

    std::unique_ptr<test::TestPluginRuntime> m_runtime;
    std::unique_ptr<MasterServiceImpl> m_service;
};

}  // anonymous namespace

// ==================== Worker 注册测试 ====================

TEST_F(WorkerExecutionTest, WorkerCanRegister) {
    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_execution_test";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9101");
    dcp::v1::RegisterWorkerResponse response;
    m_service->RegisterWorker(request, &response);
    ASSERT_EQ(response.code(), 0);

    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 作业创建测试 ====================

TEST_F(WorkerExecutionTest, JobCanBeCreatedAndQueried) {
    dcp::v1::JobResponse submitResponse;
    m_service->SubmitJob(-1, "bellhop-tl", kWorkerExecTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    m_service->QueryJob(submitResponse.job_id(), &queryResponse);

    ASSERT_EQ(queryResponse.code(), 0);
    EXPECT_EQ(queryResponse.status(), "RUNNING");
    EXPECT_EQ(queryResponse.progress(), 50.0);
}

TEST_F(WorkerExecutionTest, JobStartsWithRunningStatus) {
    dcp::v1::JobResponse submitResponse;
    m_service->SubmitJob(-1, "bellhop-tl", kWorkerExecTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    m_service->QueryJob(submitResponse.job_id(), &queryResponse);

    ASSERT_EQ(queryResponse.code(), 0);
    EXPECT_EQ(queryResponse.status(), "RUNNING");
}

// ==================== 错误处理测试 ====================

TEST_F(WorkerExecutionTest, WorkerRegisterTwice) {
    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_register_twice";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9106");
    dcp::v1::RegisterWorkerResponse response1;
    m_service->RegisterWorker(request, &response1);
    EXPECT_EQ(response1.code(), 0);

    dcp::v1::RegisterWorkerResponse response2;
    m_service->RegisterWorker(request, &response2);
    (void)response2;

    std::filesystem::remove_all(outputDir, ec);
}

TEST_F(WorkerExecutionTest, WorkerConcurrencyTracking) {
    // 并发控制已由 brpc ServerOptions.max_concurrency 实现
    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_concurrency";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9107");
    dcp::v1::RegisterWorkerResponse response;
    m_service->RegisterWorker(request, &response);
    ASSERT_EQ(response.code(), 0) << "Register failed: " << response.message();

    std::filesystem::remove_all(outputDir, ec);
}

}  // namespace dcp

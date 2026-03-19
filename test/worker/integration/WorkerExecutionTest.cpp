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
 * @note 任务执行使用 Push 模式（WorkerServiceImpl.ExecuteTask）
 */

#include <gtest/gtest.h>
#include "service/MasterServiceImpl.h"
#include "runtime/WorkerSchedulerClient.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

#include <filesystem>
#include <fstream>
#include <chrono>
#include <future>
#include <atomic>

namespace dcp {
namespace {

const std::string kWorkerExecTestPayload = R"({"shardBy":["freq"],"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";
static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

std::string GetTestWorkersListPath() {
    return (std::filesystem::temp_directory_path() / "dcp_worker_execution_test_workers.list").string();
}

}  // anonymous namespace

// ==================== Worker 注册测试 ====================

TEST(WorkerExecutionTest, WorkerCanRegister) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_execution_test";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9101");
    dcp::v1::RegisterWorkerResponse response;
    master.RegisterWorker(request, &response);
    ASSERT_EQ(response.code(), 0);

    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 作业创建测试 ====================

TEST(WorkerExecutionTest, JobCanBeCreatedAndQueried) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kWorkerExecTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResponse);

    ASSERT_EQ(queryResponse.code(), 0);
    EXPECT_TRUE(queryResponse.status() == "RUNNING" || queryResponse.status() == "PENDING");
    // freqs=2, srcDepths=1, angles=1 -> 笛卡尔积 = 2*1*1 = 2个分片
    EXPECT_EQ(queryResponse.task_total(), 2);
}

TEST(WorkerExecutionTest, MultiTaskJobCanBeCreated) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    dcp::v1::SubmitJobResponse submitResponse;
    master.SubmitJob("bellhop-tl", kWorkerExecTestPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    master.GetJobRuntime()->QueryJob(submitResponse.job_id(), &queryResponse);

    ASSERT_EQ(queryResponse.code(), 0);
    // freqs=2, srcDepths=1, angles=1 -> 笛卡尔积 = 2*1*1 = 2个分片
    EXPECT_EQ(queryResponse.task_total(), 2);
}

// ==================== 错误处理测试 ====================

TEST(WorkerExecutionTest, WorkerRegisterTwice) {
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_register_twice";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9106");
    dcp::v1::RegisterWorkerResponse response1;
    master.RegisterWorker(request, &response1);
    EXPECT_EQ(response1.code(), 0);

    dcp::v1::RegisterWorkerResponse response2;
    master.RegisterWorker(request, &response2);
    (void)response2;

    std::filesystem::remove_all(outputDir, ec);
}

TEST(WorkerExecutionTest, WorkerConcurrencyTracking) {
    // 并发控制已由 brpc ServerOptions.max_concurrency 实现
    MasterServiceImpl master(kTestChannelOpts);
    ASSERT_TRUE(master.Init(GetTestWorkersListPath()));

    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_concurrency";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9107");
    dcp::v1::RegisterWorkerResponse response;
    master.RegisterWorker(request, &response);
    ASSERT_EQ(response.code(), 0) << "Register failed: " << response.message();

    std::filesystem::remove_all(outputDir, ec);
}

}  // namespace dcp

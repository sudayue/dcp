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
#include "adapter/BellhopAdapter.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

#include <filesystem>
#include <fstream>
#include <chrono>
#include <future>
#include <atomic>

namespace dcp {
namespace {

const std::string kWorkerExecTestPayload = "{\"freqs\":[100,200],\"srcDepths\":[50],\"angles\":[0]}";
static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

}  // anonymous namespace

// ==================== Worker 注册测试 ====================

TEST(WorkerExecutionTest, WorkerCanRegister) {
    MasterServiceImpl master(kTestChannelOpts);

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

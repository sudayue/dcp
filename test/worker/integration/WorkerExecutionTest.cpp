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
#include "ManagerService.h"
#include "runtime/WorkerRuntime.h"
#include "runtime/BrpcSchedulerClient.h"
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

ManagerService CreateWorkerExecTestManager(std::function<uint64_t()> nowMsProvider) {
    ManagerService::Options options;
    options.storeType = "memory";
    return ManagerService(options, nowMsProvider);
}

}  // anonymous namespace

// ==================== Worker 心跳和状态测试 ====================

TEST(WorkerExecutionTest, WorkerCanRegisterAndHeartbeat) {
    uint64_t nowMs = 2000;
    ManagerService manager = CreateWorkerExecTestManager([&nowMs]() { return nowMs; });

    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_execution_test";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    const BellhopAdapter adapter(outputDir.string());
    WorkerRuntime workerRuntime("127.0.0.1:9101", "v1", &manager, adapter);

    const auto registerError = workerRuntime.Register();
    ASSERT_EQ(registerError.code, 0);

    const auto heartbeatError = workerRuntime.SendHeartbeat(0, 1);
    ASSERT_EQ(heartbeatError.code, 0);

    std::filesystem::remove_all(outputDir, ec);
}

TEST(WorkerExecutionTest, WorkerHeartbeatUpdatesOnlineStatus) {
    uint64_t nowMs = 4000;
    ManagerService manager = CreateWorkerExecTestManager([&nowMs]() { return nowMs; });

    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_heartbeat_test";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    const BellhopAdapter adapter(outputDir.string());
    WorkerRuntime workerRuntime("127.0.0.1:9103", "v1", &manager, adapter);

    workerRuntime.Register();

    WorkerSnapshot snap;
    bool found = manager.GetWorkerStore()->QueryWorker("127.0.0.1:9103", 15000, &snap);
    EXPECT_TRUE(found && snap.online);

    workerRuntime.SendHeartbeat(0, 1);

    found = manager.GetWorkerStore()->QueryWorker("127.0.0.1:9103", 15000, &snap);
    EXPECT_TRUE(found && snap.online);

    std::filesystem::remove_all(outputDir, ec);
}

TEST(WorkerExecutionTest, WorkerOfflineAfterTimeout) {
    uint64_t nowMs = 5000;
    ManagerService manager = CreateWorkerExecTestManager([&nowMs]() { return nowMs; });

    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_timeout_test";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    const BellhopAdapter adapter(outputDir.string());
    WorkerRuntime workerRuntime("127.0.0.1:9104", "v1", &manager, adapter);

    workerRuntime.Register();

    WorkerSnapshot snap;
    bool found = manager.GetWorkerStore()->QueryWorker("127.0.0.1:9104", 15000, &snap);
    EXPECT_TRUE(found && snap.online);

    nowMs += 16000;

    found = manager.GetWorkerStore()->QueryWorker("127.0.0.1:9104", 15000, &snap);
    EXPECT_TRUE(found);
    EXPECT_FALSE(snap.online);

    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 作业创建测试 ====================

TEST(WorkerExecutionTest, JobCanBeCreatedAndQueried) {
    uint64_t nowMs = 6000;
    ManagerService manager = CreateWorkerExecTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kWorkerExecTestPayload, "req-export", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    manager.QueryJob(submitResponse.job_id(), &queryResponse);

    ASSERT_EQ(queryResponse.code(), 0);
    EXPECT_TRUE(queryResponse.status() == "RUNNING" || queryResponse.status() == "PENDING");
    // freqs=2, srcDepths=1, angles=1 -> 笛卡尔积 = 2*1*1 = 2个分片
    EXPECT_EQ(queryResponse.task_total(), 2);
}

TEST(WorkerExecutionTest, MultiTaskJobCanBeCreated) {
    uint64_t nowMs = 7000;
    ManagerService manager = CreateWorkerExecTestManager([&nowMs]() { return nowMs; });

    dcp::v1::SubmitJobResponse submitResponse;
    manager.SubmitJob(kWorkerExecTestPayload, "req-multi-tasks", &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    dcp::v1::QueryJobResponse queryResponse;
    manager.QueryJob(submitResponse.job_id(), &queryResponse);

    ASSERT_EQ(queryResponse.code(), 0);
    // freqs=2, srcDepths=1, angles=1 -> 笛卡尔积 = 2*1*1 = 2个分片
    EXPECT_EQ(queryResponse.task_total(), 2);
}

// ==================== 错误处理测试 ====================

TEST(WorkerExecutionTest, WorkerRegisterTwice) {
    uint64_t nowMs = 8000;
    ManagerService manager = CreateWorkerExecTestManager([&nowMs]() { return nowMs; });

    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_register_twice";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    const BellhopAdapter adapter(outputDir.string());
    WorkerRuntime workerRuntime("127.0.0.1:9106", "v1", &manager, adapter);

    auto response1 = workerRuntime.Register();
    EXPECT_EQ(response1.code, 0);

    auto response2 = workerRuntime.Register();
    (void)response2;

    std::filesystem::remove_all(outputDir, ec);
}

TEST(WorkerExecutionTest, WorkerConcurrencyTracking) {
    uint64_t nowMs = 9000;
    ManagerService manager = CreateWorkerExecTestManager([&nowMs]() { return nowMs; });

    const std::filesystem::path outputDir =
        std::filesystem::temp_directory_path() / "dcp_worker_concurrency";
    std::error_code ec;
    std::filesystem::remove_all(outputDir, ec);

    const BellhopAdapter adapter(outputDir.string());
    WorkerRuntime workerRuntime("127.0.0.1:9107", "v1", &manager, adapter, 4);

    EXPECT_EQ(workerRuntime.GetRunningTaskCount(), 0);
    EXPECT_EQ(workerRuntime.GetIdleSlotCount(), 4);

    std::filesystem::remove_all(outputDir, ec);
}

}  // namespace dcp

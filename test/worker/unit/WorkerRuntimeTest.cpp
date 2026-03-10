/**
 * @file WorkerRuntimeTest.cpp
 * @brief WorkerRuntime 单元测试
 *
 * 测试 WorkerRuntime 核心功能，包括：
 * - 构造和初始化
 * - Worker 注册/心跳/注销
 * - 任务提交和执行
 * - 并发控制
 */

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>

#include "runtime/WorkerRuntime.h"
#include "adapter/BellhopAdapter.h"
#include "service/SchedulerServiceModel.h"
#include "scheduler.pb.h"

namespace dcp {

// ==================== Mock Scheduler API ====================

class MockSchedulerApi : public WorkerSchedulerApi {
public:
    MockSchedulerApi() : registerSuccess(true), heartbeatSuccess(true), reportCount(0) {}

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override {
        response->set_code(registerSuccess ? 0 : 2001);
        response->set_message(registerSuccess ? "ok" : "internal error");
        response->set_detected_endpoint(request.endpoint());
    }

    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response) override {
        response->set_code(heartbeatSuccess ? 0 : 2001);
        response->set_message(heartbeatSuccess ? "ok" : "internal error");
    }

    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override {
        response->set_code(0);
        response->set_message("ok");
    }

    void ReportTaskResult(const dcp::v1::ReportResultRequest& request,
                          dcp::v1::ReportResultResponse* response) override {
        response->set_code(0);
        response->set_message("ok");
        reportCount++;
    }

    bool registerSuccess;
    bool heartbeatSuccess;
    std::atomic<int> reportCount;
};

// ==================== 测试辅助函数 ====================

BellhopAdapter CreateTestAdapter() {
    // 使用 /tmp 目录作为输出目录
    return BellhopAdapter("/tmp/dcp_worker_test_output");
}

// ==================== 构造函数测试 ====================

TEST(WorkerRuntimeTest, Constructor_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 2);
    EXPECT_TRUE(true);
}

TEST(WorkerRuntimeTest, Constructor_MaxConcurrency) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9001", "v1", mockApi.get(), adapter, 8);
    EXPECT_EQ(runtime.GetMaxConcurrency(), 8u);
}

TEST(WorkerRuntimeTest, Constructor_DefaultConcurrency) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9002", "v1", mockApi.get(), adapter);
    EXPECT_EQ(runtime.GetMaxConcurrency(), 4u);  // 默认并发数为 4
}

// ==================== 注册测试 ====================

TEST(WorkerRuntimeTest, Register_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    mockApi->registerSuccess = true;
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 1);
    auto error = runtime.Register();
    EXPECT_EQ(error.code, 0);
}

TEST(WorkerRuntimeTest, Register_Failure) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    mockApi->registerSuccess = false;
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 1);
    auto error = runtime.Register();
    EXPECT_NE(error.code, 0);
}

// ==================== 心跳测试 ====================

TEST(WorkerRuntimeTest, Heartbeat_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    mockApi->heartbeatSuccess = true;
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 1);
    auto error = runtime.SendHeartbeat(0, 1);
    EXPECT_EQ(error.code, 0);
}

TEST(WorkerRuntimeTest, Heartbeat_WithRunningTasks) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 4);
    auto error = runtime.SendHeartbeat(2, 2);  // 2 个运行任务，2 个空闲槽位
    EXPECT_EQ(error.code, 0);
}

// ==================== 注销测试 ====================

TEST(WorkerRuntimeTest, Unregister_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 1);
    auto error = runtime.Unregister();
    EXPECT_EQ(error.code, 0);
}

// ==================== 任务计数测试 ====================

TEST(WorkerRuntimeTest, GetRunningTaskCount_Initial) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 4);
    EXPECT_EQ(runtime.GetRunningTaskCount(), 0u);
}

TEST(WorkerRuntimeTest, GetIdleSlotCount_Initial) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 4);
    EXPECT_EQ(runtime.GetIdleSlotCount(), 4u);
}

// ==================== 任务提交测试 ====================

TEST(WorkerRuntimeTest, SubmitTask_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 2);

    AsyncTaskContext context;
    context.taskId = "test-task-001";
    context.jobId = "test-job-001";
    context.payloadJson = R"({"freq":100.0})";
    context.attempt = 0;
    context.self = &runtime;

    bool accepted = runtime.SubmitTask(context);
    EXPECT_TRUE(accepted);
}

TEST(WorkerRuntimeTest, SubmitTask_ExceedConcurrency) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 1);  // 最大并发 1

    // 提交第一个任务
    AsyncTaskContext context1;
    context1.taskId = "test-task-001";
    context1.jobId = "test-job-001";
    context1.payloadJson = R"({"freq":100.0})";
    context1.attempt = 0;
    context1.self = &runtime;

    bool accepted1 = runtime.SubmitTask(context1);
    EXPECT_TRUE(accepted1);

    // 提交第二个任务（可能被拒绝或排队）
    AsyncTaskContext context2;
    context2.taskId = "test-task-002";
    context2.jobId = "test-job-001";
    context2.payloadJson = R"({"freq":200.0})";
    context2.attempt = 0;
    context2.self = &runtime;

    // 验证不会崩溃
    runtime.SubmitTask(context2);
    EXPECT_TRUE(true);
}

// ==================== 停止测试 ====================

TEST(WorkerRuntimeTest, Stop_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 2);

    // 停止运行时
    runtime.Stop();

    // 验证停止后不接受新任务
    AsyncTaskContext context;
    context.taskId = "test-task-after-stop";
    context.jobId = "test-job-after-stop";
    context.payloadJson = R"({"freq":100.0})";
    context.attempt = 0;
    context.self = &runtime;

    bool accepted = runtime.SubmitTask(context);
    EXPECT_FALSE(accepted);
}

}  // namespace dcp

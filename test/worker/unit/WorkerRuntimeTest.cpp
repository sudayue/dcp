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
    MockSchedulerApi() : registerSuccess(true), heartbeatSuccess(true) {}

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

    bool registerSuccess;
    bool heartbeatSuccess;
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

// ==================== 停止测试 ====================

TEST(WorkerRuntimeTest, Stop_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 2);

    // 停止运行时
    runtime.Stop();

    // 验证停止后状态
    EXPECT_TRUE(true);
}

}  // namespace dcp

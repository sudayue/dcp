/**
 * @file WorkerRuntimeTest.cpp
 * @brief WorkerRuntime 单元测试
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 */

#include <gtest/gtest.h>
#include "runtime/WorkerRuntime.h"
#include "adapter/BellhopAdapter.h"
#include "service/SchedulerServiceModel.h"
#include "scheduler.pb.h"
#include <filesystem>
#include <future>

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
        lastRegisterRequest = request;
    }

    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response) override {
        response->set_code(heartbeatSuccess ? 0 : 2001);
        response->set_message(heartbeatSuccess ? "ok" : "internal error");
        lastHeartbeatRequest = request;
    }

    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override {
        response->set_code(0);
        response->set_message("ok");
        lastUnregisterRequest = request;
    }

    void ReportTaskResult(const dcp::v1::ReportResultRequest& request,
                          dcp::v1::ReportResultResponse* response) override {
        response->set_code(0);
        response->set_message("ok");
        lastReportRequest = request;
    }

    bool registerSuccess;
    bool heartbeatSuccess;

    dcp::v1::RegisterWorkerRequest lastRegisterRequest;
    dcp::v1::HeartbeatRequest lastHeartbeatRequest;
    dcp::v1::UnregisterWorkerRequest lastUnregisterRequest;
    dcp::v1::ReportResultRequest lastReportRequest;
};

// ==================== 测试辅助函数 ====================

BellhopAdapter CreateTestAdapter() {
    BellhopAdapter adapter;
    return adapter;
}

// ==================== 构造函数测试 ====================

TEST(WorkerRuntimeTest, Constructor_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 2);
    EXPECT_TRUE(true);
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

// ==================== 注销测试 ====================

TEST(WorkerRuntimeTest, Unregister_Success) {
    auto mockApi = std::make_unique<MockSchedulerApi>();
    auto adapter = CreateTestAdapter();

    WorkerRuntime runtime("127.0.0.1:9000", "v1", mockApi.get(), adapter, 1);
    auto error = runtime.Unregister();
    EXPECT_EQ(error.code, 0);
}

}  // namespace dcp

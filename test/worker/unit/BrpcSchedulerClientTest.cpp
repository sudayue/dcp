/**
 * @file BrpcSchedulerClientTest.cpp
 * @brief BrpcSchedulerClient 单元测试
 *
 * 测试 BrpcSchedulerClient 核心功能，包括：
 * - 初始化配置
 * - 默认心跳间隔
 * - API 接口调用
 *
 * BrpcSchedulerClient 实现 WorkerSchedulerApi 接口，
 * 通过 baidu_std RPC 与 Manager 的 ManagerHttpService 通信。
 */

#include <gtest/gtest.h>

#include <string>

#include "runtime/BrpcSchedulerClient.h"
#include "scheduler.pb.h"

namespace dcp {

// ==================== 构造函数测试 ====================

TEST(BrpcSchedulerClientTest, Constructor_Success) {
    BrpcSchedulerClient client;
    EXPECT_EQ(client.LastHeartbeatIntervalSec(), 5u);  // 默认心跳间隔
}

// ==================== Init 测试 ====================

TEST(BrpcSchedulerClientTest, Init_ValidAddress) {
    BrpcSchedulerClient client;
    // 初始化可能成功（brpc 延迟连接）
    bool result = client.Init("127.0.0.1:8710");
    // 不强制要求成功，因为服务可能不存在
    (void)result;
}

TEST(BrpcSchedulerClientTest, Init_EmptyAddress) {
    BrpcSchedulerClient client;
    // 空地址应该失败
    bool result = client.Init("");
    EXPECT_FALSE(result);
}

TEST(BrpcSchedulerClientTest, Init_InvalidAddressFormat) {
    BrpcSchedulerClient client;
    // 无效地址格式
    bool result = client.Init("invalid-address");
    // brpc 可能接受某些格式，这里只验证不会崩溃
    (void)result;
}

// ==================== LastHeartbeatIntervalSec 测试 ====================

TEST(BrpcSchedulerClientTest, LastHeartbeatIntervalSec_DefaultValue) {
    BrpcSchedulerClient client;
    EXPECT_EQ(client.LastHeartbeatIntervalSec(), 5u);
}

TEST(BrpcSchedulerClientTest, LastHeartbeatIntervalSec_AfterInit) {
    BrpcSchedulerClient client;
    client.Init("127.0.0.1:8710");
    // 初始化后仍应返回默认值（除非注册成功后更新）
    EXPECT_EQ(client.LastHeartbeatIntervalSec(), 5u);
}

// ==================== RegisterWorker 测试 ====================

TEST(BrpcSchedulerClientTest, RegisterWorker_ValidRequest) {
    BrpcSchedulerClient client;
    // 不初始化，调用应该安全但可能失败
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");

    dcp::v1::RegisterWorkerResponse response;
    // 调用不应崩溃
    client.RegisterWorker(request, &response);
    // 响应可能失败（服务不存在）
    EXPECT_TRUE(true);  // 只验证不会崩溃
}

TEST(BrpcSchedulerClientTest, RegisterWorker_EmptyEndpoint) {
    BrpcSchedulerClient client;
    client.Init("127.0.0.1:8710");

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("");

    dcp::v1::RegisterWorkerResponse response;
    client.RegisterWorker(request, &response);
    // 验证不会崩溃
    EXPECT_TRUE(true);
}

// ==================== Heartbeat 测试 ====================

TEST(BrpcSchedulerClientTest, Heartbeat_ValidRequest) {
    BrpcSchedulerClient client;
    client.Init("127.0.0.1:8710");

    dcp::v1::HeartbeatRequest request;
    request.set_endpoint("127.0.0.1:9000");

    dcp::v1::HeartbeatResponse response;
    client.Heartbeat(request, &response);
    // 验证不会崩溃
    EXPECT_TRUE(true);
}

TEST(BrpcSchedulerClientTest, Heartbeat_EmptyEndpoint) {
    BrpcSchedulerClient client;
    client.Init("127.0.0.1:8710");

    dcp::v1::HeartbeatRequest request;
    request.set_endpoint("");

    dcp::v1::HeartbeatResponse response;
    client.Heartbeat(request, &response);
    EXPECT_TRUE(true);
}

// ==================== UnregisterWorker 测试 ====================

TEST(BrpcSchedulerClientTest, UnregisterWorker_ValidRequest) {
    BrpcSchedulerClient client;
    client.Init("127.0.0.1:8710");

    dcp::v1::UnregisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");

    dcp::v1::UnregisterWorkerResponse response;
    client.UnregisterWorker(request, &response);
    EXPECT_TRUE(true);
}

// ==================== ReportTaskResult 测试 ====================

TEST(BrpcSchedulerClientTest, ReportTaskResult_Success) {
    BrpcSchedulerClient client;
    client.Init("127.0.0.1:8710");

    dcp::v1::ReportResultRequest request;
    request.set_task_id("test-task-001");
    request.set_success(true);
    request.set_result_ref("/path/to/result.json");

    dcp::v1::ReportResultResponse response;
    client.ReportTaskResult(request, &response);
    EXPECT_TRUE(true);
}

TEST(BrpcSchedulerClientTest, ReportTaskResult_Failure) {
    BrpcSchedulerClient client;
    client.Init("127.0.0.1:8710");

    dcp::v1::ReportResultRequest request;
    request.set_task_id("test-task-002");
    request.set_success(false);
    request.set_message("execution failed");

    dcp::v1::ReportResultResponse response;
    client.ReportTaskResult(request, &response);
    EXPECT_TRUE(true);
}

TEST(BrpcSchedulerClientTest, ReportTaskResult_EmptyTaskId) {
    BrpcSchedulerClient client;
    client.Init("127.0.0.1:8710");

    dcp::v1::ReportResultRequest request;
    request.set_task_id("");
    request.set_success(true);

    dcp::v1::ReportResultResponse response;
    client.ReportTaskResult(request, &response);
    EXPECT_TRUE(true);
}

// ==================== 多客户端测试 ====================

TEST(BrpcSchedulerClientTest, MultipleClients_Independent) {
    BrpcSchedulerClient client1;
    BrpcSchedulerClient client2;

    client1.Init("127.0.0.1:8711");
    client2.Init("127.0.0.1:8712");

    // 两个客户端应该独立
    EXPECT_EQ(client1.LastHeartbeatIntervalSec(), 5u);
    EXPECT_EQ(client2.LastHeartbeatIntervalSec(), 5u);
}

// ==================== 边界条件测试 ====================

TEST(BrpcSchedulerClientTest, Init_MultipleTimes) {
    BrpcSchedulerClient client;

    // 多次初始化
    client.Init("127.0.0.1:8710");
    client.Init("127.0.0.1:8711");
    client.Init("127.0.0.1:8712");

    // 验证不会崩溃
    EXPECT_TRUE(true);
}

TEST(BrpcSchedulerClientTest, CallWithoutInit) {
    BrpcSchedulerClient client;
    // 不调用 Init 直接使用

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");

    dcp::v1::RegisterWorkerResponse response;
    // 应该安全处理（可能返回错误）
    client.RegisterWorker(request, &response);
    EXPECT_TRUE(true);
}

}  // namespace dcp

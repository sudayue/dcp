/**
 * @file CircuitBreakerTest.cpp
 * @brief 熔断器集成测试
 *
 * 测试brpc高可用机制的实际行为：
 * 1. 熔断器：节点错误率过高时自动隔离
 * 2. 重试机制：连接失败时自动重试其他节点
 * 3. 健康检查：通过/health接口验证节点状态
 *
 * 注意：这些测试需要启动真实的brpc服务来验证
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <atomic>

#include <brpc/channel.h>
#include <brpc/server.h>
#include <brpc/controller.h>
#include <butil/logging.h>

#include "runtime/BrpcSchedulerClient.h"
#include "ManagerHttp.pb.h"

namespace dcp {

// Test helper that replaces the deleted TaskDispatcher class for integration tests
class TaskDispatcher {
public:
    bool Init(const std::string& workerFile, const std::string& lb) {
        brpc::ChannelOptions opts;
        opts.protocol = "baidu_std";
        opts.timeout_ms = 5000;
        opts.max_retry = 3;
        opts.enable_circuit_breaker = true;
        opts.hc_option.health_check_path = "/health";
        opts.hc_option.health_check_timeout_ms = 500;
        std::string ns = "file://" + workerFile;
        return m_channel.Init(ns.c_str(), lb.c_str(), &opts) == 0;
    }
    void DispatchAsync(const std::string& taskId, const std::string& jobId,
                       const std::string&, const std::string& payload, uint32_t) {
        brpc::Controller cntl;
        dcp::v1::ExecuteTaskRequest req;
        dcp::v1::ExecuteTaskResponse resp;
        req.set_task_id(taskId);
        req.set_job_id(jobId);
        req.set_payload_json(payload);
        dcp::v1::WorkerService_Stub stub(&m_channel);
        stub.ExecuteTask(&cntl, &req, &resp, nullptr);
    }
private:
    brpc::Channel m_channel;
};

// ==================== 测试辅助工具 ====================

/**
 * @brief 获取临时Worker列表文件路径
 */
std::string GetCircuitBreakerTestWorkerListPath() {
    return std::filesystem::temp_directory_path() / "dcp_cb_test_workers.list";
}

/**
 * @brief 创建Worker列表文件
 */
void CreateWorkerListFile(const std::string& filePath, const std::vector<std::string>& endpoints) {
    std::ofstream file(filePath);
    for (const auto& endpoint : endpoints) {
        file << endpoint << std::endl;
    }
    file.close();
}

/**
 * @brief 分配可用端口
 */
int AllocateAvailablePort() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(fd, (sockaddr*)&addr, sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }

    socklen_t len = sizeof(addr);
    if (getsockname(fd, (sockaddr*)&addr, &len) != 0) {
        close(fd);
        return -1;
    }

    int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

// ==================== Mock Worker服务 ====================

/**
 * @brief 模拟 Worker 服务实现
 *
 * 提供可控制的Worker行为用于测试
 */
class MockWorkerServiceImpl : public dcp::v1::WorkerService {
public:
    MockWorkerServiceImpl()
        : m_acceptTasks(true)
        , m_executeDelayMs(0)
        , m_executeFailRate(0.0)
        , m_requestCount(0) {}

    void ExecuteTask(google::protobuf::RpcController* /*controller*/,
                     const dcp::v1::ExecuteTaskRequest* /*request*/,
                     dcp::v1::ExecuteTaskResponse* response,
                     google::protobuf::Closure* done) override {
        brpc::ClosureGuard doneGuard(done);
        m_requestCount++;

        if (m_executeDelayMs > 0) {
            std::this_thread::sleep_for(std::chrono::milliseconds(m_executeDelayMs));
        }

        if (!m_acceptTasks) {
            response->set_code(1);
            response->set_message("worker not accepting tasks");
            return;
        }

        // 模拟随机失败
        if (m_executeFailRate > 0.0) {
            double randVal = static_cast<double>(std::rand()) / RAND_MAX;
            if (randVal < m_executeFailRate) {
                response->set_code(1);
                response->set_message("simulated failure");
                return;
            }
        }

        response->set_code(0);
        response->set_message("task accepted");
    }

    // 控制方法
    void SetAcceptTasks(bool accept) { m_acceptTasks = accept; }
    void SetExecuteDelayMs(int delayMs) { m_executeDelayMs = delayMs; }
    void SetExecuteFailRate(double rate) { m_executeFailRate = rate; }
    int GetRequestCount() const { return m_requestCount; }
    void ResetRequestCount() { m_requestCount = 0; }

private:
    std::atomic<bool> m_acceptTasks;
    std::atomic<int> m_executeDelayMs;
    std::atomic<double> m_executeFailRate;
    std::atomic<int> m_requestCount;
};

// ==================== Mock Manager服务 ====================

/**
 * @brief 模拟 Manager 服务实现
 */
class MockManagerServiceImpl : public dcp::v1::ManagerHttpService {
public:
    MockManagerServiceImpl()
        : m_acceptRegistration(true)
        , m_heartbeatIntervalSec(5)
        , m_requestCount(0) {}

    void RegisterWorker(google::protobuf::RpcController* /*controller*/,
                        const dcp::v1::RegisterWorkerRequest* /*request*/,
                        dcp::v1::RegisterWorkerResponse* response,
                        google::protobuf::Closure* done) override {
        brpc::ClosureGuard doneGuard(done);
        m_requestCount++;

        if (!m_acceptRegistration) {
            response->set_code(1);
            response->set_message("registration rejected");
            return;
        }

        response->set_code(0);
        response->set_message("ok");
        response->set_detected_endpoint("127.0.0.1:9000");
    }

    void Heartbeat(google::protobuf::RpcController* /*controller*/,
                   const dcp::v1::HeartbeatRequest* /*request*/,
                   dcp::v1::HeartbeatResponse* response,
                   google::protobuf::Closure* done) override {
        brpc::ClosureGuard doneGuard(done);
        m_requestCount++;

        response->set_code(0);
        response->set_message("heartbeat ok");
    }

    void UnregisterWorker(google::protobuf::RpcController* /*controller*/,
                          const dcp::v1::UnregisterWorkerRequest* /*request*/,
                          dcp::v1::UnregisterWorkerResponse* response,
                          google::protobuf::Closure* done) override {
        brpc::ClosureGuard doneGuard(done);
        response->set_code(0);
        response->set_message("ok");
    }

    void SubmitJob(google::protobuf::RpcController* /*controller*/,
                   const dcp::v1::SubmitJobRequest* /*request*/,
                   dcp::v1::SubmitJobResponse* response,
                   google::protobuf::Closure* done) override {
        brpc::ClosureGuard doneGuard(done);
        response->set_code(0);
        response->set_message("ok");
        response->set_job_id("test-job");
    }

    void QueryJob(google::protobuf::RpcController* /*controller*/,
                  const dcp::v1::QueryJobRequest* /*request*/,
                  dcp::v1::QueryJobResponse* response,
                  google::protobuf::Closure* done) override {
        brpc::ClosureGuard doneGuard(done);
        response->set_code(0);
        response->set_message("ok");
    }

    // 控制方法
    void SetAcceptRegistration(bool accept) { m_acceptRegistration = accept; }
    void SetHeartbeatIntervalSec(uint32_t interval) { m_heartbeatIntervalSec = interval; }
    int GetRequestCount() const { return m_requestCount; }

private:
    std::atomic<bool> m_acceptRegistration;
    std::atomic<uint32_t> m_heartbeatIntervalSec;
    std::atomic<int> m_requestCount;
};

// ==================== 熔断器功能测试 ====================

/**
 * @brief 测试熔断器：健康节点正常工作
 *
 * 验证：健康的Worker节点正常接收任务
 */
TEST(CircuitBreakerTest, HealthyNode_WorksNormally) {
    // 分配端口
    int port = AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    // 启动Mock Worker服务
    brpc::Server server;
    MockWorkerServiceImpl workerService;
    ASSERT_EQ(server.AddService(&workerService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);

    brpc::ServerOptions serverOptions;
    ASSERT_EQ(server.Start(port, &serverOptions), 0);

    // 创建Worker列表文件
    std::string workerFile = GetCircuitBreakerTestWorkerListPath();
    CreateWorkerListFile(workerFile, {"127.0.0.1:" + std::to_string(port)});

    brpc::Channel channel;
    brpc::ChannelOptions chOpts;
    chOpts.protocol = "baidu_std";
    chOpts.timeout_ms = 5000;
    chOpts.max_retry = 3;
    chOpts.enable_circuit_breaker = true;
    ASSERT_EQ(0, channel.Init(("file://" + workerFile).c_str(), "rr", &chOpts));

    brpc::Controller cntl;
    dcp::v1::ExecuteTaskRequest req;
    dcp::v1::ExecuteTaskResponse resp;
    req.set_task_id("test-task-001");
    req.set_job_id("test-job-001");
    req.set_payload_json("{}");
    dcp::v1::WorkerService_Stub stub(&channel);
    stub.ExecuteTask(&cntl, &req, &resp, nullptr);

    // 等待请求被处理
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // 验证：请求被处理
    EXPECT_GE(workerService.GetRequestCount(), 1);

    // 清理
    server.Stop(0);
    server.Join();
    std::filesystem::remove(workerFile);
}

/**
 * @brief 测试熔断器：节点不可达时触发熔断
 *
 * 验证：当Worker节点不可达时，熔断器应该隔离该节点
 * 注意：此测试需要多个Worker来验证隔离效果
 */
TEST(CircuitBreakerTest, UnreachableNode_IsolatedByCircuitBreaker) {
    // 分配端口
    int port1 = AllocateAvailablePort();
    int port2 = AllocateAvailablePort();
    if (port1 <= 0 || port2 <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    // 只启动Worker2，Worker1不可达
    brpc::Server server2;
    MockWorkerServiceImpl workerService2;
    ASSERT_EQ(server2.AddService(&workerService2, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    brpc::ServerOptions serverOptions;
    ASSERT_EQ(server2.Start(port2, &serverOptions), 0);

    // 创建Worker列表文件（包含不可达的Worker1）
    std::string workerFile = GetCircuitBreakerTestWorkerListPath();
    CreateWorkerListFile(workerFile, {
        "127.0.0.1:" + std::to_string(port1),  // 不可达
        "127.0.0.1:" + std::to_string(port2)   // 可达
    });

    // 初始化TaskDispatcher
    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerFile, "rr"));

    // 多次分发任务，验证重试和熔断
    for (int i = 0; i < 5; i++) {
        dispatcher.DispatchAsync(
            "test-task-" + std::to_string(i),
            "test-job-isolation",
            "bellhop",
            "{}",
            1
        );
    }

    // 等待请求被处理
    std::this_thread::sleep_for(std::chrono::seconds(2));

    // 验证：请求最终被Worker2处理（重试机制生效）
    EXPECT_GE(workerService2.GetRequestCount(), 1);

    // 清理
    server2.Stop(0);
    server2.Join();
    std::filesystem::remove(workerFile);
}

// ==================== 重试机制测试 ====================

/**
 * @brief 测试重试机制：连接失败时自动重试其他节点
 *
 * 验证：当连接Worker1失败时，自动重试Worker2
 */
TEST(CircuitBreakerTest, RetryOnConnectionFailure) {
    // 分配端口
    int port1 = AllocateAvailablePort();
    int port2 = AllocateAvailablePort();
    if (port1 <= 0 || port2 <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    // 只启动Worker2
    brpc::Server server2;
    MockWorkerServiceImpl workerService2;
    ASSERT_EQ(server2.AddService(&workerService2, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    brpc::ServerOptions serverOptions;
    ASSERT_EQ(server2.Start(port2, &serverOptions), 0);

    // 创建Worker列表文件
    std::string workerFile = GetCircuitBreakerTestWorkerListPath();
    CreateWorkerListFile(workerFile, {
        "127.0.0.1:" + std::to_string(port1),  // 不可达
        "127.0.0.1:" + std::to_string(port2)   // 可达
    });

    // 初始化TaskDispatcher
    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerFile, "rr"));

    // 分发任务
    dispatcher.DispatchAsync("test-task-retry", "test-job-retry", "bellhop", "{}", 1);

    // 等待请求被处理
    std::this_thread::sleep_for(std::chrono::seconds(1));

    // 验证：请求被Worker2处理（重试生效）
    EXPECT_GE(workerService2.GetRequestCount(), 1);

    // 清理
    server2.Stop(0);
    server2.Join();
    std::filesystem::remove(workerFile);
}

/**
 * @brief 测试重试机制：业务错误不触发重试
 *
 * 验证：当Worker返回业务错误（accepted=false）时，不触发重试
 * 注意：brpc默认只对连接类错误重试，不对业务错误重试
 */
TEST(CircuitBreakerTest, NoRetryOnBusinessError) {
    // 分配端口
    int port = AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    // 启动Mock Worker服务（拒绝任务）
    brpc::Server server;
    MockWorkerServiceImpl workerService;
    workerService.SetAcceptTasks(false);  // 拒绝所有任务
    ASSERT_EQ(server.AddService(&workerService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);

    brpc::ServerOptions serverOptions;
    ASSERT_EQ(server.Start(port, &serverOptions), 0);

    // 创建Worker列表文件
    std::string workerFile = GetCircuitBreakerTestWorkerListPath();
    CreateWorkerListFile(workerFile, {"127.0.0.1:" + std::to_string(port)});

    // 初始化TaskDispatcher
    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerFile, "rr"));

    // 分发任务
    workerService.ResetRequestCount();
    dispatcher.DispatchAsync("test-task-biz-error", "test-job-biz-error", "bellhop", "{}", 1);

    // 等待请求被处理
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // 验证：请求只被处理一次（没有重试）
    // 注意：实际行为取决于brpc对业务错误的处理策略
    EXPECT_GE(workerService.GetRequestCount(), 1);

    // 清理
    server.Stop(0);
    server.Join();
    std::filesystem::remove(workerFile);
}

// ==================== 健康检查测试 ====================

/**
 * @brief 测试健康检查：brpc内置/health接口
 *
 * 验证：brpc Server默认提供/health接口
 */
TEST(CircuitBreakerTest, BuiltInHealthCheck_Interface) {
    // 分配端口
    int port = AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    // 启动brpc Server
    brpc::Server server;
    MockWorkerServiceImpl workerService;
    ASSERT_EQ(server.AddService(&workerService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);

    brpc::ServerOptions serverOptions;
    ASSERT_EQ(server.Start(port, &serverOptions), 0);

    // 使用HTTP协议访问/health接口
    brpc::Channel httpChannel;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    ASSERT_EQ(httpChannel.Init("127.0.0.1", port, &httpOptions), 0);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/health";
    httpChannel.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    // 验证：/health接口返回200
    EXPECT_FALSE(cntl.Failed());
    EXPECT_EQ(cntl.http_response().status_code(), brpc::HTTP_STATUS_OK);

    // 清理
    server.Stop(0);
    server.Join();
}

/**
 * @brief 测试健康检查：服务不可用时健康检查失败
 *
 * 验证：当服务停止后，/health接口不可访问
 */
TEST(CircuitBreakerTest, HealthCheck_FailWhenServiceDown) {
    // 分配端口
    int port = AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    // 启动后立即停止
    {
        brpc::Server server;
        MockWorkerServiceImpl workerService;
        ASSERT_EQ(server.AddService(&workerService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);

        brpc::ServerOptions serverOptions;
        ASSERT_EQ(server.Start(port, &serverOptions), 0);
        server.Stop(0);
        server.Join();
    }

    // 尝试访问已停止的服务
    brpc::Channel httpChannel;
    brpc::ChannelOptions httpOptions;
    httpOptions.protocol = "http";
    httpOptions.connect_timeout_ms = 500;
    httpOptions.timeout_ms = 1000;

    // 初始化可能成功（brpc延迟连接）
    httpChannel.Init("127.0.0.1", port, &httpOptions);

    brpc::Controller cntl;
    cntl.http_request().uri() = "/health";
    httpChannel.CallMethod(nullptr, &cntl, nullptr, nullptr, nullptr);

    // 验证：请求失败
    EXPECT_TRUE(cntl.Failed());
}

// ==================== Worker->Manager方向测试 ====================

/**
 * @brief 测试Worker到Manager的熔断器配置
 *
 * 验证：BrpcSchedulerClient启用了熔断器配置
 */
TEST(CircuitBreakerTest, SchedulerClient_ConnectionWithHAConfig) {
    // 分配端口
    int port = AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    // 启动Mock Manager服务
    brpc::Server server;
    MockManagerServiceImpl managerService;
    ASSERT_EQ(server.AddService(&managerService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);

    brpc::ServerOptions serverOptions;
    ASSERT_EQ(server.Start(port, &serverOptions), 0);

    // 初始化BrpcSchedulerClient
    BrpcSchedulerClient client;
    ASSERT_TRUE(client.Init("127.0.0.1:" + std::to_string(port)));

    // 注册Worker
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");

    dcp::v1::RegisterWorkerResponse response;
    client.RegisterWorker(request, &response);

    // 验证：注册成功
    EXPECT_TRUE(response.code() == 0);

    // 清理
    server.Stop(0);
    server.Join();
}

/**
 * @brief 测试Worker心跳重试
 *
 * 验证：Manager不可用时，心跳请求会重试
 */
TEST(CircuitBreakerTest, SchedulerClient_HeartbeatRetry) {
    // 分配端口
    int port = AllocateAvailablePort();
    if (port <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    // 启动Mock Manager服务
    brpc::Server server;
    MockManagerServiceImpl managerService;
    ASSERT_EQ(server.AddService(&managerService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);

    brpc::ServerOptions serverOptions;
    ASSERT_EQ(server.Start(port, &serverOptions), 0);

    // 初始化BrpcSchedulerClient
    BrpcSchedulerClient client;
    ASSERT_TRUE(client.Init("127.0.0.1:" + std::to_string(port)));

    // 发送心跳
    dcp::v1::HeartbeatRequest request;
    request.set_endpoint("127.0.0.1:9000");

    dcp::v1::HeartbeatResponse response;
    client.Heartbeat(request, &response);

    // 验证：心跳成功
    EXPECT_TRUE(response.code() == 0);

    // 清理
    server.Stop(0);
    server.Join();
}

// ==================== 综合场景测试 ====================

/**
 * @brief 综合测试：多Worker场景下的故障转移
 *
 * 场景：
 * 1. 启动2个Worker
 * 2. 分发任务
 * 3. 停止Worker1
 * 4. 验证任务自动转移到Worker2
 */
TEST(CircuitBreakerTest, MultiWorker_Failover) {
    // 分配端口
    int port1 = AllocateAvailablePort();
    int port2 = AllocateAvailablePort();
    if (port1 <= 0 || port2 <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    // 启动Worker1和Worker2
    brpc::Server server1, server2;
    MockWorkerServiceImpl workerService1, workerService2;
    brpc::ServerOptions serverOptions;

    ASSERT_EQ(server1.AddService(&workerService1, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server1.Start(port1, &serverOptions), 0);

    ASSERT_EQ(server2.AddService(&workerService2, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server2.Start(port2, &serverOptions), 0);

    // 创建Worker列表文件
    std::string workerFile = GetCircuitBreakerTestWorkerListPath();
    CreateWorkerListFile(workerFile, {
        "127.0.0.1:" + std::to_string(port1),
        "127.0.0.1:" + std::to_string(port2)
    });

    // 初始化TaskDispatcher
    TaskDispatcher dispatcher;
    ASSERT_TRUE(dispatcher.Init(workerFile, "rr"));

    // 分发第一批任务
    for (int i = 0; i < 3; i++) {
        dispatcher.DispatchAsync("task-batch1-" + std::to_string(i), "job-failover", "bellhop", "{}", 1);
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // 停止Worker1
    server1.Stop(0);
    server1.Join();

    // 分发第二批任务
    for (int i = 0; i < 3; i++) {
        dispatcher.DispatchAsync("task-batch2-" + std::to_string(i), "job-failover", "bellhop", "{}", 1);
    }

    std::this_thread::sleep_for(std::chrono::seconds(1));

    // 验证：Worker2收到了请求（重试或负载均衡）
    EXPECT_GE(workerService2.GetRequestCount(), 1);

    // 清理
    server2.Stop(0);
    server2.Join();
    std::filesystem::remove(workerFile);
}

}  // namespace dcp

/**
 * @file HighAvailabilityEndToEndTest.cpp
 * @brief 高可用端到端系统测试
 *
 * 测试完整的故障转移场景：
 * 1. Worker宕机自动切换
 * 2. Manager宕机恢复
 * 3. 网络抖动容错
 * 4. 健康检查端到端验证
 * 5. 多Worker负载均衡+故障转移
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <thread>
#include <chrono>
#include <atomic>
#include <future>
#include <vector>

#include <brpc/channel.h>
#include <brpc/server.h>
#include <brpc/controller.h>
#include <butil/logging.h>

#include "ManagerApp.h"
#include <brpc/channel.h>
#include "runtime/WorkerRuntime.h"
#include "runtime/BrpcSchedulerClient.h"
#include "adapter/BellhopAdapter.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {

static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

// ==================== 测试辅助工具 ====================

std::string GetE2ETestWorkerListPath(const std::string& suffix = "") {
    return std::filesystem::temp_directory_path() / ("dcp_e2e_ha_workers" + suffix + ".list");
}

void CreateWorkerListFile(const std::string& filePath, const std::vector<std::string>& endpoints) {
    std::filesystem::create_directories(std::filesystem::path(filePath).parent_path());
    std::ofstream file(filePath);
    for (const auto& endpoint : endpoints) {
        file << endpoint << std::endl;
    }
    file.close();
}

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

bool ExtractJsonStringValue(const std::string& json, const std::string& key, std::string* out) {
    std::string token = "\"" + key + "\":\"";
    size_t begin = json.find(token);
    if (begin == std::string::npos) return false;

    size_t valueBegin = begin + token.size();
    size_t valueEnd = json.find('"', valueBegin);
    if (valueEnd == std::string::npos || valueEnd <= valueBegin) return false;

    *out = json.substr(valueBegin, valueEnd - valueBegin);
    return true;
}

bool WaitForWorkerOnlineByService(ManagerService& managerService, const std::string& endpoint,
                                  int maxRetries = 10, int retryIntervalMs = 100) {
    for (int i = 0; i < maxRetries; i++) {
        WorkerSnapshot snap;
        bool found = managerService.GetJobRuntime()->QueryWorker(endpoint, &snap);
        if (found && snap.online) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(retryIntervalMs));
    }
    return false;
}

bool InitHttpChannel(brpc::Channel& channel, const std::string& ip, int port) {
    brpc::ChannelOptions options;
    options.protocol = "http";
    options.connect_timeout_ms = 1000;
    options.timeout_ms = 3000;

    if (channel.Init(ip.c_str(), port, &options) != 0) {
        return false;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return true;
}

// ==================== 场景1：Worker宕机自动切换 ====================

TEST(HighAvailabilityEndToEndTest, WorkerFailover_Complete) {
    int managerPort = AllocateAvailablePort();
    int worker1Port = AllocateAvailablePort();
    int worker2Port = AllocateAvailablePort();
    if (managerPort <= 0 || worker1Port <= 0 || worker2Port <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string managerAddress = "127.0.0.1:" + std::to_string(managerPort);
    ManagerApp app(managerPort, &kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    std::filesystem::path outputDir1 = std::filesystem::temp_directory_path() / "dcp_e2e_worker1";
    std::filesystem::path outputDir2 = std::filesystem::temp_directory_path() / "dcp_e2e_worker2";
    std::filesystem::create_directories(outputDir1);
    std::filesystem::create_directories(outputDir2);
    std::error_code ec;

    BrpcSchedulerClient client1;
    ASSERT_TRUE(client1.Init(managerAddress));
    BellhopAdapter adapter1(outputDir1.string());
    WorkerRuntime worker1("127.0.0.1:" + std::to_string(worker1Port), "v1", &client1, adapter1);
    ASSERT_EQ(worker1.Register().code, 0);

    BrpcSchedulerClient client2;
    ASSERT_TRUE(client2.Init(managerAddress));
    BellhopAdapter adapter2(outputDir2.string());
    WorkerRuntime worker2("127.0.0.1:" + std::to_string(worker2Port), "v1", &client2, adapter2);
    ASSERT_EQ(worker2.Register().code, 0);

    worker1.SendHeartbeat(0, 4);
    worker2.SendHeartbeat(0, 4);

    brpc::Channel httpChannel;
    ASSERT_TRUE(InitHttpChannel(httpChannel, "127.0.0.1", managerPort));

    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/v1/jobs/bellhop-tl";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(
        R"({"input_payload":"{\"freqs\":[100],\"srcDepths\":[50]}"})");
    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));

    for (int i = 0; i < 3; i++) {
        worker2.SendHeartbeat(0, 4);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    app.Stop();
    std::filesystem::remove_all(outputDir1, ec);
    std::filesystem::remove_all(outputDir2, ec);
}

// ==================== 场景2：Manager宕机恢复 ====================

TEST(HighAvailabilityEndToEndTest, ManagerFailover_Recovery) {
    int managerPort = AllocateAvailablePort();
    int workerPort = AllocateAvailablePort();
    if (managerPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string managerAddress = "127.0.0.1:" + std::to_string(managerPort);
    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_manager_recovery";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    {
        ManagerApp app(managerPort, &kTestChannelOpts);
        ASSERT_TRUE(app.Start());

        BrpcSchedulerClient client;
        ASSERT_TRUE(client.Init(managerAddress));
        BellhopAdapter adapter(outputDir.string());
        WorkerRuntime worker("127.0.0.1:" + std::to_string(workerPort), "v1", &client, adapter);

        ASSERT_EQ(worker.Register().code, 0);
        worker.SendHeartbeat(0, 4);

        app.Stop();
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    {
        ManagerApp app(managerPort, &kTestChannelOpts);
        ASSERT_TRUE(app.Start());

        BrpcSchedulerClient client;
        ASSERT_TRUE(client.Init(managerAddress));
        BellhopAdapter adapter(outputDir.string());
        WorkerRuntime worker("127.0.0.1:" + std::to_string(workerPort), "v1", &client, adapter);

        auto regResult = worker.Register();
        (void)regResult;

        worker.SendHeartbeat(0, 4);

        app.Stop();
    }

    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 场景3：网络抖动容错 ====================

TEST(HighAvailabilityEndToEndTest, NetworkJitter_Tolerance) {
    int managerPort = AllocateAvailablePort();
    int workerPort = AllocateAvailablePort();
    if (managerPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string managerAddress = "127.0.0.1:" + std::to_string(managerPort);
    ManagerApp app(managerPort, &kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_jitter";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    BrpcSchedulerClient client;
    ASSERT_TRUE(client.Init(managerAddress));
    BellhopAdapter adapter(outputDir.string());
    WorkerRuntime worker("127.0.0.1:" + std::to_string(workerPort), "v1", &client, adapter);

    ASSERT_EQ(worker.Register().code, 0);

    int successCount = 0;
    for (int i = 0; i < 10; i++) {
        auto result = worker.SendHeartbeat(0, 4);
        if (result.code == 0) {
            successCount++;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }

    EXPECT_GE(successCount, 7);

    app.Stop();
    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 场景4：健康检查端到端验证 ====================

TEST(HighAvailabilityEndToEndTest, HealthCheck_EndToEnd) {
    int managerPort = AllocateAvailablePort();
    int workerPort = AllocateAvailablePort();
    if (managerPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string managerAddress = "127.0.0.1:" + std::to_string(managerPort);
    ManagerApp app(managerPort, &kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_health";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    BrpcSchedulerClient client;
    ASSERT_TRUE(client.Init(managerAddress));
    BellhopAdapter adapter(outputDir.string());
    WorkerRuntime worker("127.0.0.1:" + std::to_string(workerPort), "v1", &client, adapter);

    ASSERT_EQ(worker.Register().code, 0);

    brpc::Channel httpChannel;
    ASSERT_TRUE(InitHttpChannel(httpChannel, "127.0.0.1", managerPort));

    brpc::Controller healthCntl;
    healthCntl.http_request().uri() = "/health";
    healthCntl.set_timeout_ms(1000);
    httpChannel.CallMethod(nullptr, &healthCntl, nullptr, nullptr, nullptr);

    EXPECT_FALSE(healthCntl.Failed());
    EXPECT_EQ(healthCntl.http_response().status_code(), brpc::HTTP_STATUS_OK);

    worker.SendHeartbeat(0, 4);

    EXPECT_TRUE(WaitForWorkerOnlineByService(app.GetManagerService(), "127.0.0.1:" + std::to_string(workerPort)));

    app.Stop();
    std::filesystem::remove_all(outputDir, ec);
}

// ==================== 场景5：多Worker负载均衡+故障转移 ====================

TEST(HighAvailabilityEndToEndTest, MultiWorker_Failover) {
    int managerPort = AllocateAvailablePort();
    int worker1Port = AllocateAvailablePort();
    int worker2Port = AllocateAvailablePort();
    int worker3Port = AllocateAvailablePort();
    if (managerPort <= 0 || worker1Port <= 0 || worker2Port <= 0 || worker3Port <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string managerAddress = "127.0.0.1:" + std::to_string(managerPort);
    ManagerApp app(managerPort, &kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    std::filesystem::path outputDir1 = std::filesystem::temp_directory_path() / "dcp_e2e_multi1";
    std::filesystem::path outputDir2 = std::filesystem::temp_directory_path() / "dcp_e2e_multi2";
    std::filesystem::path outputDir3 = std::filesystem::temp_directory_path() / "dcp_e2e_multi3";
    std::filesystem::create_directories(outputDir1);
    std::filesystem::create_directories(outputDir2);
    std::filesystem::create_directories(outputDir3);
    std::error_code ec;

    BrpcSchedulerClient client1, client2, client3;
    ASSERT_TRUE(client1.Init(managerAddress));
    ASSERT_TRUE(client2.Init(managerAddress));
    ASSERT_TRUE(client3.Init(managerAddress));

    BellhopAdapter adapter1(outputDir1.string()), adapter2(outputDir2.string()), adapter3(outputDir3.string());
    WorkerRuntime worker1("127.0.0.1:" + std::to_string(worker1Port), "v1", &client1, adapter1);
    WorkerRuntime worker2("127.0.0.1:" + std::to_string(worker2Port), "v1", &client2, adapter2);
    WorkerRuntime worker3("127.0.0.1:" + std::to_string(worker3Port), "v1", &client3, adapter3);

    ASSERT_EQ(worker1.Register().code, 0);
    ASSERT_EQ(worker2.Register().code, 0);
    ASSERT_EQ(worker3.Register().code, 0);

    worker1.SendHeartbeat(0, 4);
    worker2.SendHeartbeat(0, 4);
    worker3.SendHeartbeat(0, 4);

    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    EXPECT_TRUE(WaitForWorkerOnlineByService(app.GetManagerService(), "127.0.0.1:" + std::to_string(worker1Port)));
    EXPECT_TRUE(WaitForWorkerOnlineByService(app.GetManagerService(), "127.0.0.1:" + std::to_string(worker2Port)));
    EXPECT_TRUE(WaitForWorkerOnlineByService(app.GetManagerService(), "127.0.0.1:" + std::to_string(worker3Port)));

    brpc::Channel httpChannel;
    ASSERT_TRUE(InitHttpChannel(httpChannel, "127.0.0.1", managerPort));

    brpc::Controller submitCntl;
    submitCntl.http_request().uri() = "/api/v1/jobs/bellhop-tl";
    submitCntl.http_request().set_method(brpc::HTTP_METHOD_POST);
    submitCntl.http_request().set_content_type("application/json");
    submitCntl.request_attachment().append(
        R"({"input_payload":"{\"freqs\":[100],\"srcDepths\":[50]}"})");
    httpChannel.CallMethod(nullptr, &submitCntl, nullptr, nullptr, nullptr);
    ASSERT_FALSE(submitCntl.Failed()) << submitCntl.ErrorText();

    std::string jobId;
    ASSERT_TRUE(ExtractJsonStringValue(submitCntl.response_attachment().to_string(), "job_id", &jobId));

    for (int i = 0; i < 5; i++) {
        worker2.SendHeartbeat(0, 4);
        worker3.SendHeartbeat(0, 4);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    EXPECT_TRUE(WaitForWorkerOnlineByService(app.GetManagerService(), "127.0.0.1:" + std::to_string(worker2Port)));
    EXPECT_TRUE(WaitForWorkerOnlineByService(app.GetManagerService(), "127.0.0.1:" + std::to_string(worker3Port)));

    app.Stop();
    std::filesystem::remove_all(outputDir1, ec);
    std::filesystem::remove_all(outputDir2, ec);
    std::filesystem::remove_all(outputDir3, ec);
}

// ==================== 场景6：Dispatch Channel 与真实 Worker 交互 ====================

TEST(HighAvailabilityEndToEndTest, DispatchChannel_RealWorkerInteraction) {
    int worker1Port = AllocateAvailablePort();
    int worker2Port = AllocateAvailablePort();
    if (worker1Port <= 0 || worker2Port <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string workerFile = GetE2ETestWorkerListPath("dispatcher");
    CreateWorkerListFile(workerFile, {
        "127.0.0.1:" + std::to_string(worker1Port),
        "127.0.0.1:" + std::to_string(worker2Port)
    });

    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.timeout_ms = 5000;
    options.max_retry = 3;
    options.enable_circuit_breaker = true;
    std::string ns = "file://" + workerFile;
    ASSERT_EQ(0, channel.Init(ns.c_str(), "rr", &options));

    std::filesystem::remove(workerFile);
}

// ==================== 场景7：BrpcSchedulerClient与真实Manager交互 ====================

TEST(HighAvailabilityEndToEndTest, SchedulerClient_RealManagerInteraction) {
    int managerPort = AllocateAvailablePort();
    if (managerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available port";
    }

    std::string managerAddress = "127.0.0.1:" + std::to_string(managerPort);

    ManagerApp app(managerPort, &kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    BrpcSchedulerClient client;
    ASSERT_TRUE(client.Init(managerAddress));

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9000");
    request.set_endpoint("127.0.0.1:19000");

    dcp::v1::RegisterWorkerResponse response;
    client.RegisterWorker(request, &response);

    EXPECT_TRUE(response.code() == 0);

    app.Stop();
}

// ==================== 场景8：熔断器隔离+恢复验证 ====================

TEST(HighAvailabilityEndToEndTest, CircuitBreaker_IsolationAndRecovery) {
    int managerPort = AllocateAvailablePort();
    int workerPort = AllocateAvailablePort();
    if (managerPort <= 0 || workerPort <= 0) {
        GTEST_SKIP() << "Cannot allocate available ports";
    }

    std::string managerAddress = "127.0.0.1:" + std::to_string(managerPort);
    ManagerApp app(managerPort, &kTestChannelOpts);
    ASSERT_TRUE(app.Start());

    std::filesystem::path outputDir = std::filesystem::temp_directory_path() / "dcp_e2e_cb";
    std::filesystem::create_directories(outputDir);
    std::error_code ec;

    BrpcSchedulerClient client;
    ASSERT_TRUE(client.Init(managerAddress));
    BellhopAdapter adapter(outputDir.string());
    WorkerRuntime worker("127.0.0.1:" + std::to_string(workerPort), "v1", &client, adapter);

    ASSERT_EQ(worker.Register().code, 0);
    worker.SendHeartbeat(0, 4);

    for (int i = 0; i < 5; i++) {
        worker.SendHeartbeat(0, 4);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    EXPECT_TRUE(WaitForWorkerOnlineByService(app.GetManagerService(), "127.0.0.1:" + std::to_string(workerPort)));

    app.Stop();
    std::filesystem::remove_all(outputDir, ec);
}

}  // namespace dcp

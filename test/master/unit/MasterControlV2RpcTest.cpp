/**
 * @file MasterControlV2RpcTest.cpp
 * @brief Master v2 Worker 控制面注册、心跳与完整 Plugin 报告测试
 */

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include "Runtime/RuntimeDb.h"
#include "Worker/MasterControlV2Rpc.h"
#include "Worker/WorkerProbeClient.h"
#include "Worker/WorkerService.h"
#include "worker_execution_v2.pb.h"

namespace dcp {
namespace {

class FakeWorkerExecutionV2Service final : public dcp::worker::v2::WorkerExecutionV2Service
{
public:
    void WorkerProbe(google::protobuf::RpcController*, const dcp::worker::v2::WorkerProbeRequest*,
                     dcp::worker::v2::WorkerProbeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_instance_id(instanceId);
        response->set_capacity(capacity);
    }

    void Calculate(google::protobuf::RpcController*, const dcp::worker::v2::WorkerCalculateRequest*,
                   dcp::worker::v2::WorkerCalculateResponse*, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
    }

    std::string instanceId = "worker-instance-a";
    std::uint32_t capacity = 4;
};

class MasterControlV2RpcTest : public ::testing::Test
{
protected:
    MasterControlV2RpcTest()
        : m_databasePath("/tmp/dcp_master_control_v2_" + std::to_string(getpid()) + ".db"),
          m_runtimeDb(RuntimeDbOptions{m_databasePath, "master"}),
          m_workerService({}, m_runtimeDb),
          m_rpc(m_workerService, [this](const std::string&) { return m_probeResult; })
    {
        std::filesystem::remove(m_databasePath);
        m_runtimeDb.Initialize(getpid());
        m_probeResult = {true, "worker-instance-a", 4, {}};
    }

    ~MasterControlV2RpcTest() override
    {
        m_runtimeDb.Close();
        std::filesystem::remove(m_databasePath);
    }

    dcp::master::v2::RegisterWorkerResponse Register(const std::string& instanceId, std::uint32_t capacity = 4,
                                                     const std::string& endpoint = "127.0.0.1:19001")
    {
        dcp::master::v2::RegisterWorkerRequest request;
        request.set_endpoint(endpoint);
        request.set_instance_id(instanceId);
        request.set_capacity(capacity);
        dcp::master::v2::RegisterWorkerResponse response;
        m_rpc.RegisterWorker(request, &response);
        return response;
    }

    std::string m_databasePath;
    RuntimeDb m_runtimeDb;
    WorkerService m_workerService;
    WorkerProbeResult m_probeResult;
    MasterControlV2Rpc m_rpc;
};

TEST_F(MasterControlV2RpcTest, RegisterRequiresProbeIdentityAndCapacityMatch)
{
    m_probeResult.instanceId = "different-instance";
    EXPECT_FALSE(Register("worker-instance-a").success());
    EXPECT_EQ(0U, m_workerService.WorkerCount());

    m_probeResult.instanceId = "worker-instance-a";
    m_probeResult.capacity = 8;
    EXPECT_FALSE(Register("worker-instance-a", 4).success());
    EXPECT_EQ(0U, m_workerService.WorkerCount());

    m_probeResult.capacity = 4;
    EXPECT_TRUE(Register("worker-instance-a").success());
    EXPECT_EQ(1U, m_workerService.WorkerCount());
}

TEST_F(MasterControlV2RpcTest, DelayedOldRegisterCannotReplaceNewInstance)
{
    m_probeResult.instanceId = "worker-instance-b";
    ASSERT_TRUE(Register("worker-instance-b").success());

    const auto staleResponse = Register("worker-instance-a");

    EXPECT_FALSE(staleResponse.success());
    EXPECT_TRUE(m_workerService.TouchWorker({"127.0.0.1:19001", "worker-instance-b"}));
    EXPECT_FALSE(m_workerService.TouchWorker({"127.0.0.1:19001", "worker-instance-a"}));
}

TEST_F(MasterControlV2RpcTest, StaleConcurrentRegistrationCannotOverwriteNewInstance)
{
    std::mutex probeMutex;
    std::condition_variable probeCondition;
    int probeCalls = 0;
    bool firstProbeEntered = false;
    bool releaseFirstProbe = false;
    MasterControlV2Rpc concurrentRpc(m_workerService, [&](const std::string&) {
        std::unique_lock<std::mutex> lock(probeMutex);
        const int callNumber = ++probeCalls;
        if (callNumber == 1) {
            firstProbeEntered = true;
            probeCondition.notify_all();
            probeCondition.wait(lock, [&]() { return releaseFirstProbe; });
            return WorkerProbeResult{true, "worker-instance-a", 4, {}};
        }
        probeCondition.notify_all();
        return WorkerProbeResult{true, "worker-instance-b", 4, {}};
    });

    const auto makeRequest = [](const std::string& instanceId) {
        dcp::master::v2::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:19001");
        request.set_instance_id(instanceId);
        request.set_capacity(4);
        return request;
    };

    dcp::master::v2::RegisterWorkerResponse oldResponse;
    dcp::master::v2::RegisterWorkerResponse newResponse;
    std::thread oldRegistration([&]() {
        concurrentRpc.RegisterWorker(makeRequest("worker-instance-a"), &oldResponse);
    });
    {
        std::unique_lock<std::mutex> lock(probeMutex);
        probeCondition.wait(lock, [&]() { return firstProbeEntered; });
    }

    std::thread newRegistration([&]() {
        concurrentRpc.RegisterWorker(makeRequest("worker-instance-b"), &newResponse);
    });
    {
        std::unique_lock<std::mutex> lock(probeMutex);
        probeCondition.wait(lock, [&]() { return probeCalls == 2; });
        releaseFirstProbe = true;
    }
    probeCondition.notify_all();
    oldRegistration.join();
    newRegistration.join();

    EXPECT_FALSE(oldResponse.success());
    EXPECT_TRUE(newResponse.success());
    EXPECT_FALSE(m_workerService.TouchWorker({"127.0.0.1:19001", "worker-instance-a"}));
    EXPECT_TRUE(m_workerService.TouchWorker({"127.0.0.1:19001", "worker-instance-b"}));
}

TEST_F(MasterControlV2RpcTest, DifferentEndpointsCanProbeConcurrently)
{
    std::mutex probeMutex;
    std::condition_variable probeCondition;
    int enteredProbes = 0;
    bool releaseProbes = false;
    MasterControlV2Rpc concurrentRpc(m_workerService, [&](const std::string& endpoint) {
        std::unique_lock<std::mutex> lock(probeMutex);
        ++enteredProbes;
        probeCondition.notify_all();
        probeCondition.wait(lock, [&]() { return releaseProbes; });
        return WorkerProbeResult{true, endpoint == "127.0.0.1:19001" ? "worker-instance-a" : "worker-instance-b", 4,
                                 {}};
    });

    const auto makeRequest = [](const std::string& endpoint, const std::string& instanceId) {
        dcp::master::v2::RegisterWorkerRequest request;
        request.set_endpoint(endpoint);
        request.set_instance_id(instanceId);
        request.set_capacity(4);
        return request;
    };

    dcp::master::v2::RegisterWorkerResponse firstResponse;
    dcp::master::v2::RegisterWorkerResponse secondResponse;
    std::thread first([&]() {
        concurrentRpc.RegisterWorker(makeRequest("127.0.0.1:19001", "worker-instance-a"), &firstResponse);
    });
    std::thread second([&]() {
        concurrentRpc.RegisterWorker(makeRequest("127.0.0.1:19002", "worker-instance-b"), &secondResponse);
    });

    bool bothProbesEntered = false;
    {
        std::unique_lock<std::mutex> lock(probeMutex);
        bothProbesEntered =
            probeCondition.wait_for(lock, std::chrono::seconds(1), [&]() { return enteredProbes == 2; });
        releaseProbes = true;
    }
    probeCondition.notify_all();
    first.join();
    second.join();

    EXPECT_TRUE(bothProbesEntered);
    EXPECT_TRUE(firstResponse.success());
    EXPECT_TRUE(secondResponse.success());
    EXPECT_TRUE(m_workerService.TouchWorker({"127.0.0.1:19001", "worker-instance-a"}));
    EXPECT_TRUE(m_workerService.TouchWorker({"127.0.0.1:19002", "worker-instance-b"}));
}

TEST_F(MasterControlV2RpcTest, StaleHeartbeatAndPluginReportAreRejectedAfterReplacement)
{
    ASSERT_TRUE(Register("worker-instance-a").success());
    m_probeResult.instanceId = "worker-instance-b";
    ASSERT_TRUE(Register("worker-instance-b").success());

    dcp::master::v2::WorkerHeartbeatRequest heartbeat;
    heartbeat.set_endpoint("127.0.0.1:19001");
    heartbeat.set_instance_id("worker-instance-a");
    dcp::master::v2::WorkerHeartbeatResponse heartbeatResponse;
    m_rpc.WorkerHeartbeat(heartbeat, &heartbeatResponse);
    EXPECT_FALSE(heartbeatResponse.registered());

    dcp::master::v2::ReportPluginsRequest report;
    report.set_endpoint("127.0.0.1:19001");
    report.set_instance_id("worker-instance-a");
    auto* plugin = report.add_plugins();
    plugin->set_type(dcp::common::v2::Plugin::MODEL);
    plugin->set_subtype("acoustic");
    plugin->set_id(12);
    plugin->set_name("Bellhop 声场模型");
    dcp::master::v2::ReportPluginsResponse reportResponse;
    m_rpc.ReportPlugins(report, &reportResponse);

    EXPECT_FALSE(reportResponse.success());
    EXPECT_TRUE(m_workerService.ListPlugins().empty());
}

TEST_F(MasterControlV2RpcTest, ReportPluginsReplacesFullSetAndRequiresConsistentName)
{
    ASSERT_TRUE(Register("worker-instance-a").success());

    dcp::master::v2::ReportPluginsRequest report;
    report.set_endpoint("127.0.0.1:19001");
    report.set_instance_id("worker-instance-a");
    auto* acoustic = report.add_plugins();
    acoustic->set_type(dcp::common::v2::Plugin::MODEL);
    acoustic->set_subtype("acoustic");
    acoustic->set_id(12);
    acoustic->set_name("Bellhop 声场模型");
    dcp::master::v2::ReportPluginsResponse response;
    m_rpc.ReportPlugins(report, &response);
    ASSERT_TRUE(response.success()) << response.message();

    const std::vector<PluginInfo> first = m_workerService.ListPlugins();
    ASSERT_EQ(1U, first.size());
    EXPECT_EQ("model/acoustic/12", MakeRouteKey(first.front().key));
    EXPECT_EQ("Bellhop 声场模型", first.front().name);

    m_probeResult.instanceId = "worker-instance-b";
    ASSERT_TRUE(Register("worker-instance-b", 4, "127.0.0.1:19002").success());
    dcp::master::v2::ReportPluginsRequest conflictingReport = report;
    conflictingReport.set_endpoint("127.0.0.1:19002");
    conflictingReport.set_instance_id("worker-instance-b");
    conflictingReport.mutable_plugins(0)->set_name("冲突名称");
    m_rpc.ReportPlugins(conflictingReport, &response);
    EXPECT_FALSE(response.success());

    report.clear_plugins();
    m_rpc.ReportPlugins(report, &response);
    ASSERT_TRUE(response.success());
    EXPECT_TRUE(m_workerService.ListPlugins().empty());
}

TEST_F(MasterControlV2RpcTest, LegacySnapshotCannotOverwriteV2PluginSet)
{
    ASSERT_TRUE(Register("worker-instance-a").success());
    dcp::master::v2::ReportPluginsRequest report;
    report.set_endpoint("127.0.0.1:19001");
    report.set_instance_id("worker-instance-a");
    auto* plugin = report.add_plugins();
    plugin->set_type(dcp::common::v2::Plugin::MODEL);
    plugin->set_subtype("acoustic");
    plugin->set_id(12);
    plugin->set_name("Bellhop 声场模型");
    dcp::master::v2::ReportPluginsResponse reportResponse;
    m_rpc.ReportPlugins(report, &reportResponse);
    ASSERT_TRUE(reportResponse.success());

    // C09.1-04：v2 ReportPlugins 为唯一 Plugin 集合来源
    dcp::master::v2::ReportPluginsRequest reportPlugins;
    reportPlugins.set_endpoint("127.0.0.1:19001");
    reportPlugins.set_instance_id("worker-instance-a");
    auto* reported = reportPlugins.add_plugins();
    reported->set_type(dcp::common::v2::Plugin::MODEL);
    reported->set_subtype("acoustic");
    reported->set_id(12);
    reported->set_name("Bellhop 声场模型");
    dcp::master::v2::ReportPluginsResponse reportPluginsResponse;
    m_rpc.ReportPlugins(reportPlugins, &reportPluginsResponse);
    ASSERT_TRUE(reportPluginsResponse.success());

    const auto plugins = m_workerService.ListPlugins();
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("model/acoustic/12", MakeRouteKey(plugins.front().key));
}

TEST(WorkerProbeClientTest, CallsWorkerV2ProbeWithoutRetries)
{
    FakeWorkerExecutionV2Service service;
    brpc::Server server;
    ASSERT_EQ(0, server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, server.Start("127.0.0.1:0", nullptr));
    const std::string endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);

    WorkerProbeClient client({100, 500});
    const WorkerProbeResult result = client.Probe(endpoint);

    EXPECT_TRUE(result.succeeded);
    EXPECT_EQ("worker-instance-a", result.instanceId);
    EXPECT_EQ(4U, result.capacity);
    server.Stop(0);
    server.Join();
}

}  // namespace
}  // namespace dcp

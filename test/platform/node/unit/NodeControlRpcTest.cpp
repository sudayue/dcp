#include <filesystem>
#include <string>
#include <variant>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include "contracts/PluginRegistration.h"
#include "infra/identity/Uuid.h"
#include "node/NodeControlRpc.h"
#include "node/NodeDirectory.h"
#include "node/NodeProbeClient.h"
#include "node/NodeService.h"
#include "node_execution_v12.pb.h"
#include "projection/RuntimeDb.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {
class NodeControlRpcTest : public ::testing::Test
{
protected:
    NodeControlRpcTest()
        : m_path("/tmp/dcp_master_control_" + GenerateUuidV4() + ".db")
        , m_db(RuntimeDbOptions{m_path, "master"})
        , m_service({})
        , m_rpc(m_service, [this](const std::string&) {
            ++m_probes;
            return m_probe;
        })
    {
        m_db.Initialize(getpid());
        m_instanceId = GenerateUuidV4();
        m_probe = {true, m_instanceId, 4, {}};
        m_descriptor.publishedLimits = test::kTestPublishedLimits;
        m_descriptor.contract.release.pluginId = "test.echo";
        m_descriptor.displayName = "测试计算";
        m_descriptor.contract.release.version = "1.0";
        m_descriptor.contract.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    }
    ~NodeControlRpcTest() override
    {
        m_db.Close();
        std::filesystem::remove(m_path);
        std::filesystem::remove(m_path + "-wal");
        std::filesystem::remove(m_path + "-shm");
    }
    node::v12::RegisterWorkerRequest MakeRegister() const
    {
        node::v12::RegisterWorkerRequest request;

        request.set_endpoint("127.0.0.1:19001");
        request.set_instance_id(m_instanceId);
        request.set_capacity(4);
        return request;
    }
    bool Register()
    {
        node::v12::RegisterWorkerResponse response;
        m_rpc.RegisterWorker(MakeRegister(), &response);
        return response.success();
    }
    node::v12::ReportPluginsRequest MakeReport() const
    {
        node::v12::ReportPluginsRequest request;
        request.set_report_sequence(++m_reportSequence);

        request.set_endpoint("127.0.0.1:19001");
        request.set_instance_id(m_instanceId);
        protocol::v12::WriteInstanceAdvertisement(
            test::AdvertisePlugin(m_descriptor, m_instanceId), request.add_plugins()
        );
        return request;
    }
    std::string m_path;
    RuntimeDb m_db;
    NodeService m_service;
    NodeControlRpc m_rpc;
    NodeProbeResult m_probe;
    std::string m_instanceId;
    PluginAdvertisement m_descriptor;
    int m_probes = 0;
    mutable std::uint64_t m_reportSequence = 0;
};

TEST_F(NodeControlRpcTest, InvalidUuidAndEndpointAreRejectedBeforeProbe)
{
    auto request = MakeRegister();
    node::v12::RegisterWorkerResponse response;

    request.set_instance_id("worker-a");
    m_rpc.RegisterWorker(request, &response);
    EXPECT_FALSE(response.success());
    request = MakeRegister();
    request.set_endpoint("127.0.0.1:0");
    m_rpc.RegisterWorker(request, &response);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(m_probes, 0);
    EXPECT_TRUE(Register());
    EXPECT_EQ(m_probes, 1);
}

TEST_F(NodeControlRpcTest, ProbeMustConfirmCurrentInstanceAndCapacity)
{
    m_probe.instanceId = GenerateUuidV4();
    EXPECT_FALSE(Register());
    m_probe.instanceId = m_instanceId;
    m_probe.capacity = 8;
    EXPECT_FALSE(Register());
    EXPECT_EQ(m_service.NodeCount(), 0U);
    m_probe.capacity = 4;
    EXPECT_TRUE(Register());
}

TEST_F(NodeControlRpcTest, InvalidAndConflictingReportLeavePreviousFullSnapshot)
{
    ASSERT_TRUE(Register());
    auto request = MakeReport();
    node::v12::ReportPluginsResponse response;
    m_rpc.ReportPlugins(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    request.mutable_plugins(0)->mutable_plugin()->mutable_definition()->set_version("2.0");
    m_rpc.ReportPlugins(request, &response);
    EXPECT_FALSE(response.success());
    request = MakeReport();
    request.mutable_plugins(0)->mutable_plugin()->mutable_definition()->clear_operations();
    m_rpc.ReportPlugins(request, &response);
    EXPECT_FALSE(response.success());
    const auto current = m_service.ListPluginPublications();
    ASSERT_EQ(current.size(), 1U);
    request = MakeReport();
    request.clear_plugins();
    m_rpc.ReportPlugins(request, &response);
    EXPECT_TRUE(response.success());
    EXPECT_TRUE(m_service.ListPluginPublications().empty());
}

TEST_F(NodeControlRpcTest, CapacityProfilesAreNeverCombined)
{
    ASSERT_TRUE(Register());
    m_descriptor.publishedLimits.maxInputBytes = 16;
    m_descriptor.publishedLimits.maxResultBytes = 4096;
    auto request = MakeReport();
    auto second = m_descriptor;
    second.displayName = "另一展示名称";
    second.publishedLimits.maxInputBytes = 1024;
    second.publishedLimits.maxResultBytes = 16;
    protocol::v12::WriteInstanceAdvertisement(test::AdvertisePlugin(second, m_instanceId, 1), request.add_plugins());
    node::v12::ReportPluginsResponse response;
    m_rpc.ReportPlugins(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    const PluginSelection selection{
        {m_descriptor.contract.release.pluginId, m_descriptor.contract.release.version}, "echo.copy"
    };
    const auto unavailable = m_service.ReserveNode(selection, 1025);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(unavailable));
    EXPECT_EQ(std::get<ReserveFailure>(unavailable), ReserveFailure::kNotFound);
    auto reserved = m_service.ReserveNode(selection, 100);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(reserved));
    EXPECT_EQ(std::get<NodeReservation>(reserved).Target().advertisement.publishedLimits.maxResultBytes, 16U);
}

TEST_F(NodeControlRpcTest, ReplacementRejectsOldHeartbeatAndFullReport)
{
    ASSERT_TRUE(Register());
    auto oldReport = MakeReport();
    const auto oldInstance = m_instanceId;
    m_instanceId = GenerateUuidV4();
    m_probe.instanceId = m_instanceId;
    ASSERT_TRUE(Register());
    node::v12::WorkerHeartbeatRequest request;

    request.set_endpoint("127.0.0.1:19001");
    request.set_instance_id(oldInstance);
    node::v12::WorkerHeartbeatResponse heartbeat;
    m_rpc.WorkerHeartbeat(request, &heartbeat);
    EXPECT_FALSE(heartbeat.registered());
    node::v12::ReportPluginsResponse response;
    m_rpc.ReportPlugins(oldReport, &response);
    EXPECT_FALSE(response.success());
    EXPECT_TRUE(m_service.ListPluginPublications().empty());
}

TEST_F(NodeControlRpcTest, UnavailableProjectionDoesNotPreventRegistrationOrRouting)
{
    m_db.Close();
    ASSERT_TRUE(Register());
    node::v12::ReportPluginsResponse response;
    m_rpc.ReportPlugins(MakeReport(), &response);
    ASSERT_TRUE(response.success()) << response.message();
    const PluginSelection selection{
        {m_descriptor.contract.release.pluginId, m_descriptor.contract.release.version}, "echo.copy"
    };
    EXPECT_TRUE(std::holds_alternative<NodeReservation>(m_service.ReserveNode(selection, 10)));
}

TEST_F(NodeControlRpcTest, SourceSequenceFencesDelayedSameInstanceReport)
{
    ASSERT_TRUE(Register());
    auto oldReport = MakeReport();
    node::v12::ReportPluginsResponse response;
    m_rpc.ReportPlugins(oldReport, &response);
    ASSERT_TRUE(response.success());
    auto latest = MakeReport();
    latest.clear_plugins();
    m_rpc.ReportPlugins(latest, &response);
    ASSERT_TRUE(response.success());
    m_rpc.ReportPlugins(oldReport, &response);
    EXPECT_FALSE(response.success());
    latest.set_report_sequence(0);
    m_rpc.ReportPlugins(latest, &response);
    EXPECT_FALSE(response.success());
    EXPECT_TRUE(m_service.ListPluginPublications().empty());
}

TEST_F(NodeControlRpcTest, FullReportLimitIsSharedWithDirectoryAndRejectsWholeOversizedSnapshot)
{
    ASSERT_TRUE(Register());
    auto request = MakeReport();
    request.clear_plugins();
    for (std::size_t index = 0; index < kMaxReportedPluginInstances; ++index) {
        protocol::v12::WriteInstanceAdvertisement(
            test::AdvertisePlugin(m_descriptor, m_instanceId, index), request.add_plugins()
        );
    }
    node::v12::ReportPluginsResponse response;
    m_rpc.ReportPlugins(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    const auto snapshot = m_service.CaptureSnapshot();
    ASSERT_EQ(snapshot.size(), 1U);
    ASSERT_EQ(snapshot.front().instances.size(), kMaxReportedPluginInstances);
    protocol::v12::WriteInstanceAdvertisement(
        test::AdvertisePlugin(m_descriptor, m_instanceId, kMaxReportedPluginInstances), request.add_plugins()
    );
    request.set_report_sequence(request.report_sequence() + 1);
    m_rpc.ReportPlugins(request, &response);
    EXPECT_FALSE(response.success());
    const auto unchanged = m_service.CaptureSnapshot();
    ASSERT_EQ(unchanged.size(), 1U);
    EXPECT_EQ(unchanged.front().sequence, snapshot.front().sequence);
    EXPECT_EQ(unchanged.front().instances.size(), kMaxReportedPluginInstances);
    EXPECT_FALSE(m_service.ListPluginPublications().empty());
}

class ProbeWorker final : public node::v12::NodeExecutionService
{
public:
    void WorkerProbe(
        google::protobuf::RpcController*, const node::v12::WorkerProbeRequest*,
        node::v12::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++calls;

        response->set_instance_id(instanceId);
        response->set_capacity(capacity);
        response->set_compute_capacity(computeCapacity);
    }
    std::uint32_t capacity = 2;
    std::uint32_t computeCapacity = 2;
    std::string instanceId = GenerateUuidV4();
    int calls = 0;
};

TEST(WorkerProbeTest, RejectsZeroCapacityAndMalformedIdentityWithoutRetries)
{
    ProbeWorker service;
    brpc::Server server;
    ASSERT_EQ(server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    const auto endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    NodeProbeClient client({100, 500});
    EXPECT_TRUE(client.Probe(endpoint).succeeded);
    service.capacity = 0;
    EXPECT_FALSE(client.Probe(endpoint).succeeded);
    service.capacity = 2;
    service.computeCapacity = 0;
    EXPECT_FALSE(client.Probe(endpoint).succeeded);
    service.computeCapacity = 2;
    service.instanceId = "bad-instance";
    EXPECT_FALSE(client.Probe(endpoint).succeeded);
    EXPECT_EQ(service.calls, 4);
    server.Stop(0);
    server.Join();
}
}  // namespace
}  // namespace dcp

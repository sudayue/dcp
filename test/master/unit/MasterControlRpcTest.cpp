#include <filesystem>
#include <string>
#include <variant>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <unistd.h>

#include "Identity/Uuid.h"
#include "common/Protocol/ExecutionV3Codec.h"
#include "rpc/node/MasterControlRpc.h"
#include "rpc/node/WorkerProbeClient.h"
#include "runtime/node/WorkerService.h"
#include "runtime/projection/RuntimeDb.h"
#include "worker_execution_v3.pb.h"

namespace dcp {
namespace {
class MasterControlRpcTest : public ::testing::Test
{
protected:
    MasterControlRpcTest()
        : m_path("/tmp/dcp_master_control_" + GenerateUuidV4() + ".db")
        , m_db(RuntimeDbOptions{m_path, "master"})
        , m_service({}, m_db)
        , m_rpc(m_service, [this](const std::string&) {
            ++m_probes;
            return m_probe;
        })
    {
        m_db.Initialize(getpid());
        m_instanceId = GenerateUuidV4();
        m_probe = {true, m_instanceId, 4, {}};
        m_descriptor.pluginId = "test.echo";
        m_descriptor.displayName = "测试计算";
        m_descriptor.version = "1.0";
        m_descriptor.packageDigest.assign(64, 'a');
        m_descriptor.operations = {{"echo.copy", {"echo.input", 1}, {"echo.output", 1}}};
    }
    ~MasterControlRpcTest() override
    {
        m_db.Close();
        std::filesystem::remove(m_path);
        std::filesystem::remove(m_path + "-wal");
        std::filesystem::remove(m_path + "-shm");
    }
    master::v3::RegisterWorkerRequest MakeRegister() const
    {
        master::v3::RegisterWorkerRequest request;
        request.set_protocol_version(protocol::kExecutionProtocolVersion);
        request.set_endpoint("127.0.0.1:19001");
        request.set_instance_id(m_instanceId);
        request.set_capacity(4);
        return request;
    }
    bool Register()
    {
        master::v3::RegisterWorkerResponse response;
        m_rpc.RegisterWorker(MakeRegister(), &response);
        return response.success();
    }
    master::v3::ReportPluginsRequest MakeReport() const
    {
        master::v3::ReportPluginsRequest request;
        request.set_report_sequence(++m_reportSequence);
        request.set_protocol_version(protocol::kExecutionProtocolVersion);
        request.set_endpoint("127.0.0.1:19001");
        request.set_instance_id(m_instanceId);
        protocol::WriteDescriptor(m_descriptor, request.add_plugins());
        return request;
    }
    std::string m_path;
    RuntimeDb m_db;
    WorkerService m_service;
    MasterControlRpc m_rpc;
    WorkerProbeResult m_probe;
    std::string m_instanceId;
    PluginDescriptor m_descriptor;
    int m_probes = 0;
    mutable std::uint64_t m_reportSequence = 0;
};

TEST_F(MasterControlRpcTest, InvalidVersionUuidAndEndpointAreRejectedBeforeProbe)
{
    auto request = MakeRegister();
    master::v3::RegisterWorkerResponse response;
    request.set_protocol_version(2);
    m_rpc.RegisterWorker(request, &response);
    EXPECT_FALSE(response.success());
    EXPECT_EQ(response.protocol_version(), 3U);
    request = MakeRegister();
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

TEST_F(MasterControlRpcTest, ProbeMustConfirmCurrentInstanceAndCapacity)
{
    m_probe.instanceId = GenerateUuidV4();
    EXPECT_FALSE(Register());
    m_probe.instanceId = m_instanceId;
    m_probe.capacity = 8;
    EXPECT_FALSE(Register());
    EXPECT_EQ(m_service.WorkerCount(), 0U);
    m_probe.capacity = 4;
    EXPECT_TRUE(Register());
}

TEST_F(MasterControlRpcTest, InvalidAndConflictingReportLeavePreviousFullSnapshot)
{
    ASSERT_TRUE(Register());
    auto request = MakeReport();
    master::v3::ReportPluginsResponse response;
    m_rpc.ReportPlugins(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    request.mutable_plugins(0)->set_package_digest(std::string(64, 'b'));
    m_rpc.ReportPlugins(request, &response);
    EXPECT_FALSE(response.success());
    request = MakeReport();
    request.mutable_plugins(0)->clear_operations();
    m_rpc.ReportPlugins(request, &response);
    EXPECT_FALSE(response.success());
    const auto current = m_service.ListPluginDescriptors();
    ASSERT_EQ(current.size(), 1U);
    EXPECT_EQ(current.front().packageDigest, m_descriptor.packageDigest);
    request = MakeReport();
    request.clear_plugins();
    m_rpc.ReportPlugins(request, &response);
    EXPECT_TRUE(response.success());
    EXPECT_TRUE(m_service.ListPluginDescriptors().empty());
}

TEST_F(MasterControlRpcTest, CapacityProfilesAreNeverCombined)
{
    ASSERT_TRUE(Register());
    m_descriptor.limits.maxInputBytes = 16;
    m_descriptor.limits.maxResultBytes = 4096;
    auto request = MakeReport();
    auto second = m_descriptor;
    second.displayName = "另一展示名称";
    second.limits.maxInputBytes = 1024;
    second.limits.maxResultBytes = 16;
    protocol::WriteDescriptor(second, request.add_plugins());
    master::v3::ReportPluginsResponse response;
    m_rpc.ReportPlugins(request, &response);
    ASSERT_TRUE(response.success()) << response.message();
    const PluginSelection selection{
        m_descriptor.pluginId, m_descriptor.version, m_descriptor.packageDigest, "echo.copy", {"echo.input", 1}
    };
    const auto unavailable = m_service.ReserveWorker(selection, 100, 100);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(unavailable));
    EXPECT_EQ(std::get<ReserveFailure>(unavailable), ReserveFailure::kNotFound);
    auto reserved = m_service.ReserveWorker(selection, 100, 16);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(reserved));
    EXPECT_EQ(std::get<WorkerReservation>(reserved).Target().descriptor.limits.maxResultBytes, 16U);
}

TEST_F(MasterControlRpcTest, ReplacementRejectsOldHeartbeatAndFullReport)
{
    ASSERT_TRUE(Register());
    auto oldReport = MakeReport();
    const auto oldInstance = m_instanceId;
    m_instanceId = GenerateUuidV4();
    m_probe.instanceId = m_instanceId;
    ASSERT_TRUE(Register());
    master::v3::WorkerHeartbeatRequest request;
    request.set_protocol_version(3);
    request.set_endpoint("127.0.0.1:19001");
    request.set_instance_id(oldInstance);
    master::v3::WorkerHeartbeatResponse heartbeat;
    m_rpc.WorkerHeartbeat(request, &heartbeat);
    EXPECT_FALSE(heartbeat.registered());
    master::v3::ReportPluginsResponse response;
    m_rpc.ReportPlugins(oldReport, &response);
    EXPECT_FALSE(response.success());
    EXPECT_TRUE(m_service.ListPluginDescriptors().empty());
}

TEST_F(MasterControlRpcTest, UnavailableProjectionDoesNotPreventRegistrationOrRouting)
{
    m_db.Close();
    ASSERT_TRUE(Register());
    master::v3::ReportPluginsResponse response;
    m_rpc.ReportPlugins(MakeReport(), &response);
    ASSERT_TRUE(response.success()) << response.message();
    const PluginSelection selection{
        m_descriptor.pluginId, m_descriptor.version, m_descriptor.packageDigest, "echo.copy", {"echo.input", 1}
    };
    EXPECT_TRUE(std::holds_alternative<WorkerReservation>(m_service.ReserveWorker(selection, 10, 10)));
}

TEST_F(MasterControlRpcTest, SourceSequenceFencesDelayedSameInstanceReport)
{
    ASSERT_TRUE(Register());
    auto oldReport = MakeReport();
    master::v3::ReportPluginsResponse response;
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
    EXPECT_TRUE(m_service.ListPluginDescriptors().empty());
}

class ProbeWorker final : public worker::v3::WorkerExecutionService
{
public:
    void WorkerProbe(
        google::protobuf::RpcController*, const worker::v3::WorkerProbeRequest* request,
        worker::v3::WorkerProbeResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++calls;
        response->set_protocol_version(version);
        response->set_instance_id(instanceId);
        response->set_capacity(capacity);
        EXPECT_EQ(request->protocol_version(), 3U);
    }
    void Execute(
        google::protobuf::RpcController*, const execution::v3::ExecuteRequest*, execution::v3::ExecuteResponse*,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
    }
    std::uint32_t version = 3;
    std::uint32_t capacity = 2;
    std::string instanceId = GenerateUuidV4();
    int calls = 0;
};

TEST(WorkerProbeTest, RejectsWrongProtocolAndMalformedIdentityWithoutRetries)
{
    ProbeWorker service;
    brpc::Server server;
    ASSERT_EQ(server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    const auto endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    WorkerProbeClient client({100, 500});
    EXPECT_TRUE(client.Probe(endpoint).succeeded);
    service.version = 2;
    EXPECT_FALSE(client.Probe(endpoint).succeeded);
    service.version = 3;
    service.instanceId = "bad-instance";
    EXPECT_FALSE(client.Probe(endpoint).succeeded);
    EXPECT_EQ(service.calls, 3);
    server.Stop(0);
    server.Join();
}
}  // namespace
}  // namespace dcp

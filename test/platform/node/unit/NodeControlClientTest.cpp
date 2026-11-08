/**
 * @file NodeControlClientTest.cpp
 * @brief Worker 控制面会话测试
 */

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <future>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "contracts/PluginRegistration.h"
#include "dcp/ProtocolVersion.h"
#include "execution/PluginDirectory.h"
#include "execution/PluginService.h"
#include "infra/identity/Uuid.h"
#include "node/NodeControlClient.h"
#include "node/NodeReportLimits.h"
#include "node/NodeSession.h"
#include "node_control.pb.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/ScopeExit.h"
#include "transport/ExecutionCodec.h"

namespace dcp {
namespace {

PluginInstanceAdvertisement WireSizedInstance(std::size_t targetSize)
{
    PluginInstanceAdvertisement candidate;
    const std::size_t operationCount = targetSize < 1024 ? 1 : 64;
    for (std::size_t nameBytes = 4; nameBytes <= kMaxPluginOperationNameBytes; ++nameBytes) {
        PluginAdvertisement descriptor;
        descriptor.contract.release = {"p", "1"};
        descriptor.publishedLimits = {1, 0, 0, 1, 1};
        for (std::size_t index = 0; index < operationCount; ++index) {
            auto name = "op." + std::to_string(index);
            if (name.size() < nameBytes) {
                name.append(nameBytes - name.size(), 'x');
            }
            descriptor.contract.operations.push_back({std::move(name), PayloadEncoding::kJson, PayloadEncoding::kJson});
        }
        auto instance = test::AdvertisePlugin(std::move(descriptor), "11111111-1111-4111-8111-111111111111");
        instance.instanceName = "i";
        dcp::common::PluginInstanceAdvertisement encoded;
        protocol::WriteInstanceAdvertisement(instance, &encoded);
        if (encoded.ByteSizeLong() > targetSize) {
            break;
        }
        candidate = std::move(instance);
    }
    // 一个额外展示字符覆盖长度前缀变化跳过的单字节，所有字段仍满足正式元数据上限。
    for (std::size_t instanceNameBytes : {1, 2}) {
        candidate.instanceName.assign(instanceNameBytes, 'i');
        for (std::size_t displayBytes = 0; displayBytes <= kMaxPluginDisplayNameBytes; ++displayBytes) {
            candidate.advertisement.displayName.assign(displayBytes, 'x');
            dcp::common::PluginInstanceAdvertisement encoded;
            protocol::WriteInstanceAdvertisement(candidate, &encoded);
            if (encoded.ByteSizeLong() == targetSize) {
                return candidate;
            }
        }
    }
    throw std::logic_error("测试无法构造指定编码长度的有效实例广告");
}

dcp::node::ReportPluginsChunkRequest CompleteWireRequest(const NodePluginReport& report)
{
    dcp::node::ReportPluginsChunkRequest request;
    request.set_endpoint(report.session.endpoint);
    request.set_instance_id(report.session.instanceId);
    request.set_report_sequence(report.reportSequence);
    request.set_total_plugins(static_cast<std::uint32_t>(report.instances.size()));
    request.set_finish(true);
    for (const auto& instance : report.instances) {
        protocol::WriteInstanceAdvertisement(instance, request.add_plugins());
    }
    return request;
}

bool SendReport(const NodeSessionPorts& ports, const NodePluginReport& report)
{
    return ports.report(
        report.session, report.reportSequence,
        std::make_shared<const std::vector<PluginInstanceAdvertisement>>(report.instances)
    );
}

bool WaitUntil(const std::function<bool()>& predicate, std::chrono::milliseconds timeout = std::chrono::seconds(2))
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return predicate();
}

class FakeMasterControl final : public dcp::node::NodeControlService
{
public:
    void RegisterWorker(
        google::protobuf::RpcController*, const dcp::node::RegisterWorkerRequest* request,
        dcp::node::RegisterWorkerResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::unique_lock<std::mutex> lock(m_mutex);
        ++m_registerCalls;
        m_condition.notify_all();
        m_condition.wait(lock, [this] { return !m_blockRegister; });
        m_lastEndpoint = request->endpoint();
        m_lastInstanceId = request->instance_id();
        m_lastCapacity = request->capacity();
        EXPECT_EQ(request->protocol_version(), protocol::kRpcVersion);
        response->set_protocol_version(protocol::kRpcVersion);
        response->set_success(m_acceptRegister);
        response->set_control_instance_id(m_controlInstanceId);
        response->set_message(m_acceptRegister ? "ok" : "拒绝注册");
    }

    void WorkerHeartbeat(
        google::protobuf::RpcController*, const dcp::node::WorkerHeartbeatRequest*,
        dcp::node::WorkerHeartbeatResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::lock_guard<std::mutex> lock(m_mutex);
        ++m_heartbeatCalls;

        response->set_registered(m_registered);
        m_registered = true;
    }

    void ReportPluginsChunk(
        google::protobuf::RpcController*, const dcp::node::ReportPluginsChunkRequest* request,
        dcp::node::ReportPluginsChunkResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard doneGuard(done);
        std::function<void()> callback;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            ++m_pluginReportCalls;
            if (request->offset() == 0) {
                EXPECT_GT(request->report_sequence(), m_lastReportSequence);
            } else {
                EXPECT_EQ(request->report_sequence(), m_lastReportSequence);
            }
            m_lastReportSequence = request->report_sequence();
            m_reportChunks.push_back(*request);
            m_reportTimes.push_back(std::chrono::steady_clock::now());
            m_lastPluginCount = request->plugins_size();
            m_lastProfiles.assign(request->plugins().begin(), request->plugins().end());
            if (!request->plugins().empty()) {
                m_lastPluginName = request->plugins(0).plugin().definition().display_name();
            }

            response->set_success(!m_rejectReports);
            response->set_committed(!m_rejectReports && request->finish());
            response->set_message(m_rejectReports ? "暂不可用" : "ok");
            callback = std::move(m_onReport);
        }
        if (callback) {
            callback();
        }
    }

    bool Start()
    {
        brpc::ServiceOptions options;
        options.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
        if (m_server.AddService(static_cast<dcp::node::NodeControlService*>(this), options) != 0) {
            return false;
        }
        return m_server.Start("127.0.0.1:0", nullptr) == 0;
    }

    void Stop()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    std::string Address() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

    int RegisterCalls() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_registerCalls;
    }

    int PluginReportCalls() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_pluginReportCalls;
    }

    int LastPluginCount() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastPluginCount;
    }

    std::string LastPluginName() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastPluginName;
    }

    void LoseRegistration()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_registered = false;
    }

    void RejectReports(bool reject)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_rejectReports = reject;
    }

    int HeartbeatCalls() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_heartbeatCalls;
    }

    std::vector<std::chrono::steady_clock::time_point> ReportTimes() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reportTimes;
    }

    void OnNextReport(std::function<void()> callback)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_onReport = std::move(callback);
    }

    void BlockRegister()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blockRegister = true;
    }
    void ReleaseRegister()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blockRegister = false;
        m_condition.notify_all();
    }
    void SetControlInstanceId(std::string instanceId)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_controlInstanceId = std::move(instanceId);
    }
    std::vector<dcp::common::PluginInstanceAdvertisement> LastProfiles() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_lastProfiles;
    }
    std::vector<dcp::node::ReportPluginsChunkRequest> ReportChunks() const
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reportChunks;
    }

    bool m_acceptRegister = true;

private:
    mutable std::mutex m_mutex;
    brpc::Server m_server;
    std::condition_variable m_condition;
    bool m_blockRegister = false;
    std::string m_controlInstanceId = "11111111-1111-4111-8111-111111111111";
    std::vector<dcp::common::PluginInstanceAdvertisement> m_lastProfiles;
    std::vector<dcp::node::ReportPluginsChunkRequest> m_reportChunks;
    bool m_registered = true;
    bool m_rejectReports = false;
    int m_registerCalls = 0;
    int m_heartbeatCalls = 0;
    int m_pluginReportCalls = 0;
    std::uint64_t m_lastReportSequence = 0;
    std::vector<std::chrono::steady_clock::time_point> m_reportTimes;
    std::function<void()> m_onReport;
    int m_lastPluginCount = 0;
    std::string m_lastEndpoint;
    std::string m_lastInstanceId;
    std::string m_lastPluginName;
    std::uint32_t m_lastCapacity = 0;
};

class NodeControlClientTest : public ::testing::Test
{
protected:
    void SetUp() override { ASSERT_TRUE(m_master.Start()); }
    void TearDown() override { m_master.Stop(); }

    NodeControlClientOptions Options() const { return {m_master.Address(), 200, 1000}; }

    NodeSessionOptions SessionOptions() const
    {
        return {{"127.0.0.1:8720", "11111111-1111-4111-8111-111111111111"}, 4, std::chrono::milliseconds(20)};
    }

    void AddPlugin(
        std::size_t inputSize = 1024, std::size_t resultSize = 1024,
        const std::string& instanceId = "22222222-2222-4222-8222-222222222222",
        const std::string& endpoint = "127.0.0.1:9200"
    )
    {
        PluginInstanceAdvertisement command;
        command.advertisement.publishedLimits = test::kTestPublishedLimits;
        command.advertisement.contract.release.pluginId = "test.model";
        command.advertisement.displayName = "Bellhop 声场模型";
        command.advertisement.contract.release.version = "1.0";
        command.advertisement.contract.operations = {{"model.calculate", PayloadEncoding::kJson, PayloadEncoding::kJson}
        };
        command.instanceName = "模型实例";
        command.advertisement.publishedLimits.maxInputBytes = inputSize;
        command.advertisement.publishedLimits.maxResultBytes = resultSize;
        command.instanceId = instanceId;
        command.rpcEndpoint = endpoint;
        ASSERT_TRUE(dcp::test::RegisterPlugin(m_directory, test::EnabledRegistration(command)).IsSuccess());
    }

    FakeMasterControl m_master;
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory};
};

TEST_F(NodeControlClientTest, RegistersAndReportsEmptyProjection)
{
    auto sessionOptions = SessionOptions();
    auto clientOptions = Options();
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    ASSERT_TRUE(WaitUntil([this]() { return m_master.PluginReportCalls() > 0; }));

    EXPECT_EQ("11111111-1111-4111-8111-111111111111", session.InstanceId());
    EXPECT_GE(m_master.RegisterCalls(), 1);
    EXPECT_GE(m_master.PluginReportCalls(), 1);
    EXPECT_EQ(0, m_master.LastPluginCount());
    session.Stop();
}

TEST_F(NodeControlClientTest, SingleItemLengthPrefixesPreserve127And128ByteMessages)
{
    NodeControlClient client(Options());
    const auto ports = client.Ports();
    NodePluginReport report;
    report.session = SessionOptions().session;
    report.reportSequence = 1;
    report.instances = {WireSizedInstance(127), WireSizedInstance(128)};
    ASSERT_TRUE(ports.registerNode(report.session, 4));
    ASSERT_TRUE(SendReport(ports, report));
    const auto chunks = m_master.ReportChunks();
    ASSERT_EQ(chunks.size(), 1U);
    ASSERT_EQ(chunks.front().plugins_size(), 2);
    EXPECT_EQ(chunks.front().plugins(0).ByteSizeLong(), 127U);
    EXPECT_EQ(chunks.front().plugins(1).ByteSizeLong(), 128U);
    EXPECT_EQ(chunks.front().SerializeAsString(), CompleteWireRequest(report).SerializeAsString());
}

TEST_F(NodeControlClientTest, ExactChunkLimitAndTerminalFlagSplitPreserveAllInstances)
{
    auto options = Options();
    options.rpcTimeout = 5000;
    NodeControlClient client(options);
    const auto ports = client.Ports();
    NodePluginReport report;
    report.session = SessionOptions().session;
    ASSERT_TRUE(ports.registerNode(report.session, 4));
    const auto prototype = WireSizedInstance(kNodeReportChunkBytes / 128 - 4);
    for (std::size_t noFinishGap : {2, 1}) {
        SCOPED_TRACE(noFinishGap);
        ++report.reportSequence;
        report.instances.assign(128, prototype);
        auto expected = CompleteWireRequest(report);
        expected.set_finish(false);
        ASSERT_LT(expected.ByteSizeLong(), kNodeReportChunkBytes - noFinishGap);
        const auto growth = kNodeReportChunkBytes - noFinishGap - expected.ByteSizeLong();
        const auto lastSize = expected.plugins(127).ByteSizeLong() + growth;
        report.instances.back() = WireSizedInstance(lastSize);
        for (std::size_t index = 0; index < report.instances.size(); ++index) {
            report.instances[index].instanceId = GenerateUuidV4();
            report.instances[index].rpcEndpoint = "127.0.0.1:" + std::to_string(20000 + index);
        }
        expected = CompleteWireRequest(report);
        ASSERT_EQ(expected.ByteSizeLong(), kNodeReportChunkBytes + 2 - noFinishGap);
        const auto previousChunks = m_master.ReportChunks().size();
        ASSERT_TRUE(SendReport(ports, report));
        const auto chunks = m_master.ReportChunks();
        const auto newChunks = chunks.size() - previousChunks;
        ASSERT_EQ(newChunks, noFinishGap == 2 ? 1U : 2U);
        const auto& first = chunks[previousChunks];
        EXPECT_EQ(first.offset(), 0U);
        if (noFinishGap == 2) {
            EXPECT_EQ(first.ByteSizeLong(), kNodeReportChunkBytes);
        } else {
            EXPECT_EQ(first.plugins_size(), 127);
            EXPECT_FALSE(first.finish());
            EXPECT_EQ(chunks.back().offset(), 127U);
        }
        std::size_t index = 0;
        for (std::size_t chunk = previousChunks; chunk < chunks.size(); ++chunk) {
            EXPECT_LE(chunks[chunk].ByteSizeLong(), kNodeReportChunkBytes);
            for (const auto& instance : chunks[chunk].plugins()) {
                EXPECT_EQ(instance.SerializeAsString(), expected.plugins(static_cast<int>(index)).SerializeAsString());
                ++index;
            }
        }
        EXPECT_EQ(index, report.instances.size());
        EXPECT_TRUE(chunks.back().finish());
    }
}

TEST_F(NodeControlClientTest, Offset128UsesItsActualHeaderLength)
{
    auto options = Options();
    options.rpcTimeout = 5000;
    NodeControlClient client(options);
    const auto ports = client.Ports();
    NodePluginReport report;
    report.session = SessionOptions().session;
    report.reportSequence = 1;
    report.instances.assign(128, WireSizedInstance(kNodeReportChunkBytes / 128 - 4));
    auto firstChunk = CompleteWireRequest(report);
    firstChunk.set_total_plugins(256);
    firstChunk.set_finish(false);
    ASSERT_LT(firstChunk.ByteSizeLong(), kNodeReportChunkBytes);
    const auto growth = kNodeReportChunkBytes - firstChunk.ByteSizeLong();
    report.instances.back() = WireSizedInstance(firstChunk.plugins(127).ByteSizeLong() + growth);
    const auto repeated = report.instances;
    report.instances.insert(report.instances.end(), repeated.begin(), repeated.end());
    for (std::size_t index = 0; index < report.instances.size(); ++index) {
        report.instances[index].instanceId = GenerateUuidV4();
        report.instances[index].rpcEndpoint = "127.0.0.1:" + std::to_string(20000 + index);
    }
    ASSERT_TRUE(ports.registerNode(report.session, 4));
    ASSERT_TRUE(SendReport(ports, report));
    const auto chunks = m_master.ReportChunks();
    ASSERT_EQ(chunks.size(), 3U);
    EXPECT_EQ(chunks.front().plugins_size(), 128);
    EXPECT_EQ(chunks.front().ByteSizeLong(), kNodeReportChunkBytes);
    EXPECT_FALSE(chunks.front().finish());
    EXPECT_EQ(chunks[1].offset(), 128U);
    EXPECT_EQ(chunks[1].plugins_size(), 127);
    EXPECT_FALSE(chunks[1].finish());
    EXPECT_EQ(chunks.back().offset(), 255U);
    EXPECT_EQ(chunks.back().plugins_size(), 1);
    EXPECT_TRUE(chunks.back().finish());
    EXPECT_LE(chunks.back().ByteSizeLong(), kNodeReportChunkBytes);
}

TEST_F(NodeControlClientTest, PluginChangeTriggersFullReport)
{
    auto sessionOptions = SessionOptions();
    auto clientOptions = Options();
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    ASSERT_TRUE(WaitUntil([this]() { return m_master.PluginReportCalls() > 0; }));
    AddPlugin();
    session.NotifyPluginsChanged();

    ASSERT_TRUE(WaitUntil([this]() { return m_master.LastPluginCount() == 1; }));
    EXPECT_EQ("Bellhop 声场模型", m_master.LastPluginName());
    session.Stop();
}

TEST_F(NodeControlClientTest, AddAndRemoveAreReportedWellBeforeLongHeartbeatDeadline)
{
    auto sessionOptions = SessionOptions();
    auto options = Options();
    sessionOptions.heartbeatInterval = std::chrono::seconds(3);
    auto clientOptions = options;
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    ASSERT_TRUE(WaitUntil([&] { return m_master.PluginReportCalls() == 1; }));
    AddPlugin();
    session.NotifyPluginsChanged();
    EXPECT_TRUE(WaitUntil([&] { return m_master.LastPluginCount() == 1; }, std::chrono::milliseconds(300)));
    const auto instance = m_directory.Find("22222222-2222-4222-8222-222222222222");
    if (!instance) {
        FAIL() << "目录未返回已登记的插件实例";
    }
    EXPECT_TRUE(m_directory
                    .Remove(
                        {instance->rpcEndpoint, instance->instanceId, instance->registrationSessionId},
                        node_execution::PluginRemovalReason::kRuntimeReplaced
                    )
                    .has_value());
    session.NotifyPluginsChanged();
    EXPECT_TRUE(WaitUntil([&] { return m_master.LastPluginCount() == 0; }, std::chrono::milliseconds(300)));
    const auto start = std::chrono::steady_clock::now();
    session.Stop();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(200));
}

TEST_F(NodeControlClientTest, ChangeDuringReportIsNotLost)
{
    auto sessionOptions = SessionOptions();
    auto options = Options();
    sessionOptions.heartbeatInterval = std::chrono::seconds(3);
    auto clientOptions = options;
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    m_master.OnNextReport([&] {
        AddPlugin();
        session.NotifyPluginsChanged();
    });
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    EXPECT_TRUE(WaitUntil([&] { return m_master.LastPluginCount() == 1; }, std::chrono::milliseconds(300)));
    EXPECT_EQ(2, m_master.PluginReportCalls());
}

TEST_F(NodeControlClientTest, ContinuousChangesDoNotPostponeHeartbeats)
{
    auto sessionOptions = SessionOptions();
    auto options = Options();
    sessionOptions.heartbeatInterval = std::chrono::milliseconds(100);
    auto clientOptions = options;
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(350);
    do {
        AddPlugin();
        session.NotifyPluginsChanged();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const auto instance = m_directory.Find("22222222-2222-4222-8222-222222222222");
        if (!instance) {
            FAIL() << "目录未返回已登记的插件实例";
        }
        ASSERT_TRUE(m_directory
                        .Remove(
                            {instance->rpcEndpoint, instance->instanceId, instance->registrationSessionId},
                            node_execution::PluginRemovalReason::kRuntimeReplaced
                        )
                        .has_value());
        session.NotifyPluginsChanged();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    } while (std::chrono::steady_clock::now() < deadline);
    EXPECT_GE(m_master.HeartbeatCalls(), 3);
    EXPECT_GT(m_master.PluginReportCalls(), 3);
}

TEST_F(NodeControlClientTest, DirtyNotificationsCannotInterruptBackoffButStopCan)
{
    auto sessionOptions = SessionOptions();
    auto options = Options();
    sessionOptions.heartbeatInterval = std::chrono::milliseconds(50);
    m_master.RejectReports(true);
    auto clientOptions = options;
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
    do {
        session.NotifyPluginsChanged();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    } while (std::chrono::steady_clock::now() < deadline);
    const auto times = m_master.ReportTimes();
    ASSERT_GE(times.size(), 3U);
    EXPECT_LE(times.size(), 4U);
    EXPECT_GE(times[1] - times[0], std::chrono::milliseconds(45));
    EXPECT_GE(times[2] - times[1], std::chrono::milliseconds(95));
    const auto start = std::chrono::steady_clock::now();
    session.Stop();
    EXPECT_LT(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(100));
}

TEST_F(NodeControlClientTest, LostHeartbeatRegistrationIsRecovered)
{
    auto sessionOptions = SessionOptions();
    auto clientOptions = Options();
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    const int initialCalls = m_master.RegisterCalls();
    m_master.LoseRegistration();

    ASSERT_TRUE(WaitUntil([this, initialCalls]() { return m_master.RegisterCalls() > initialCalls; }));
    session.Stop();
}

TEST_F(NodeControlClientTest, ReportPluginsRejectionRetriesWithBackoff)
{
    auto sessionOptions = SessionOptions();
    m_master.RejectReports(true);
    auto clientOptions = Options();
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    ASSERT_TRUE(WaitUntil([this]() { return m_master.PluginReportCalls() > 2; }));

    m_master.RejectReports(false);
    AddPlugin();
    session.NotifyPluginsChanged();
    ASSERT_TRUE(WaitUntil([this]() { return m_master.LastPluginCount() == 1; }));
    EXPECT_EQ("Bellhop 声场模型", m_master.LastPluginName());
    session.Stop();
}

TEST_F(NodeControlClientTest, SustainedRejectionDoesNotStormMaster)
{
    auto sessionOptions = SessionOptions();
    // 退避失效时循环以 RPC 往返频率重试（数百次/窗口），退避生效时约 3~4 次
    NodeControlClientOptions options = Options();
    sessionOptions.heartbeatInterval = std::chrono::milliseconds(50);
    m_master.RejectReports(true);
    auto clientOptions = options;
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    const int reportCalls = m_master.PluginReportCalls();
    session.Stop();

    EXPECT_GE(reportCalls, 2);
    EXPECT_LE(reportCalls, 10);
}

TEST_F(NodeControlClientTest, RegistrationFailureAndStopAreDeterministic)
{
    auto sessionOptions = SessionOptions();
    m_master.m_acceptRegister = false;
    auto clientOptions = Options();
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    EXPECT_FALSE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    session.Stop();
    session.Stop();
}

TEST_F(NodeControlClientTest, ConcurrentStopWaitsForInitialRegistrationAndPreventsBackgroundStart)
{
    auto sessionOptions = SessionOptions();
    auto options = Options();
    options.rpcTimeout = 2000;
    auto clientOptions = options;
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    m_master.BlockRegister();
    auto start = std::async(std::launch::async, [&] {
        return session.Start([this] { return m_plugins.InstanceAdvertisements(); });
    });
    const bool entered = WaitUntil([this] { return m_master.RegisterCalls() == 1; });
    auto stop = std::async(std::launch::async, [&] { session.Stop(); });
    const auto stoppedEarly = stop.wait_for(std::chrono::milliseconds(50));
    m_master.ReleaseRegister();
    EXPECT_TRUE(entered);
    EXPECT_EQ(stoppedEarly, std::future_status::timeout);
    EXPECT_FALSE(start.get());
    stop.get();
    EXPECT_EQ(m_master.PluginReportCalls(), 0);
    EXPECT_FALSE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
}

TEST_F(NodeControlClientTest, InvalidControlIdentityFailsAndCanRetryAfterRollback)
{
    auto sessionOptions = SessionOptions();
    auto clientOptions = Options();
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    m_master.SetControlInstanceId("invalid-control-instance");
    EXPECT_FALSE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    m_master.SetControlInstanceId("11111111-1111-4111-8111-111111111111");
    EXPECT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    EXPECT_TRUE(WaitUntil([this] { return m_master.PluginReportCalls() > 0; }));
    session.Stop();
}

TEST_F(NodeControlClientTest, ReportsAllActualInstancesEvenWithIdenticalDescriptions)
{
    auto sessionOptions = SessionOptions();
    AddPlugin(16, 4096);
    AddPlugin(1024, 16, GenerateUuidV4(), "127.0.0.1:9201");
    AddPlugin(16, 4096, GenerateUuidV4(), "127.0.0.1:9202");
    auto clientOptions = Options();
    NodeControlClient client(clientOptions);
    NodeSession session(sessionOptions, client.Ports());
    ASSERT_TRUE(session.Start([this] { return m_plugins.InstanceAdvertisements(); }));
    ASSERT_TRUE(WaitUntil([this] { return m_master.LastPluginCount() == 3; }));
    const auto profiles = m_master.LastProfiles();
    ASSERT_EQ(profiles.size(), 3U);
    for (const auto& profile : profiles) {
        EXPECT_EQ(profile.plugin().definition().plugin_id(), "test.model");
        EXPECT_EQ(profile.plugin().definition().operations_size(), 1);
        EXPECT_TRUE(
            (profile.plugin().enabled_operations(0).max_input_size() == 16 &&
             profile.plugin().enabled_operations(0).max_result_size() == 4096) ||
            (profile.plugin().enabled_operations(0).max_input_size() == 1024 &&
             profile.plugin().enabled_operations(0).max_result_size() == 16)
        );
    }
    session.Stop();
}

class DelayedChunkControl final : public dcp::node::NodeControlService
{
public:
    void RegisterWorker(
        google::protobuf::RpcController*, const dcp::node::RegisterWorkerRequest*,
        dcp::node::RegisterWorkerResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_protocol_version(responseVersion);
        response->set_success(true);
        response->set_control_instance_id(controlInstanceId);
    }
    void ReportPluginsChunk(
        google::protobuf::RpcController*, const dcp::node::ReportPluginsChunkRequest* request,
        dcp::node::ReportPluginsChunkResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        ++chunks;
        EXPECT_LE(request->ByteSizeLong(), kNodeReportChunkBytes);
        EXPECT_FALSE(request->finish());
        // 单块耗时明显小于整份期限；三个块的累计耗时则超过期限。
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
        if (request->finish()) {
            published = true;
        }
        response->set_success(true);
        response->set_committed(request->finish());
    }
    const std::string controlInstanceId = GenerateUuidV4();
    std::uint32_t responseVersion = protocol::kRpcVersion;
    int chunks = 0;
    bool published = false;
};

TEST(NodeControlVersionTest, MissingOrWrongResponseVersionRejectsSuccessfulRegistration)
{
    DelayedChunkControl service;
    brpc::Server server;
    ASSERT_EQ(server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    test::ScopeExit stop([&] {
        server.Stop(0);
        server.Join();
    });
    NodeControlClient client({"127.0.0.1:" + std::to_string(server.listen_address().port), 1000, 1000});
    const auto ports = client.Ports();
    const NodeSessionIdentity identity{"127.0.0.1:19001", GenerateUuidV4()};
    for (const auto version : {0U, protocol::kRpcVersion - 1, protocol::kRpcVersion + 1}) {
        service.responseVersion = version;
        EXPECT_FALSE(ports.registerNode(identity, 4));
    }
    service.responseVersion = protocol::kRpcVersion;
    EXPECT_EQ(ports.registerNode(identity, 4), service.controlInstanceId);
}

TEST(NodeControlChunkDeadlineTest, WholeReportDeadlineIsNotRenewedForEachRpcChunk)
{
    DelayedChunkControl service;
    brpc::Server server;
    ASSERT_EQ(server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    test::ScopeExit stopServer([&] {
        server.Stop(0);
        server.Join();
    });
    const auto endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    NodeControlClient client({endpoint, 1000, 1000});
    const auto ports = client.Ports();
    NodePluginReport report;
    report.session = {"127.0.0.1:19001", GenerateUuidV4()};
    report.reportSequence = 1;
    ASSERT_TRUE(ports.registerNode(report.session, 4));
    PluginAdvertisement descriptor;
    descriptor.contract.release = {"test.report.deadline", "1.0"};
    descriptor.publishedLimits = test::kTestPublishedLimits;
    for (std::size_t index = 0; index < 64; ++index) {
        auto name = "operation." + std::to_string(index);
        name.append(128 - name.size(), 'x');
        descriptor.contract.operations.push_back({std::move(name), PayloadEncoding::kJson, PayloadEncoding::kJson});
    }
    for (std::size_t index = 0; index < 320; ++index) {
        report.instances.push_back(test::AdvertisePlugin(descriptor, report.session.instanceId, index));
    }
    EXPECT_FALSE(SendReport(ports, report));
    stopServer.Run();
    EXPECT_GE(service.chunks, 2);
    EXPECT_LE(service.chunks, 3);
    EXPECT_FALSE(service.published);
}

TEST(NodeControlClientOptionsTest, RejectsInvalidTransportAndSessionBudgetsAtTheirOwners)
{
    NodeControlClientOptions transport;
    transport.rpcTimeout = -1;
    EXPECT_THROW(NodeControlClient{transport}, std::invalid_argument);
    transport = {};
    transport.connectTimeout = 0;
    EXPECT_THROW(NodeControlClient{transport}, std::invalid_argument);

    NodeSessionOptions session{{"127.0.0.1:8720", "11111111-1111-4111-8111-111111111111"}, 0};
    NodeSessionPorts ports;
    ports.registerNode = [](const auto&, auto) { return std::optional<std::string>{"control"}; };
    ports.heartbeat = [](const auto&) { return true; };
    ports.report = [](const auto&, auto, NodePluginSnapshot) { return true; };
    EXPECT_THROW((NodeSession{session, ports}), std::invalid_argument);
    session.capacity = 4;
    session.heartbeatInterval = std::chrono::milliseconds(0);
    EXPECT_THROW((NodeSession{session, ports}), std::invalid_argument);
}

}  // namespace
}  // namespace dcp

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <unistd.h>

#include "contracts/PluginContract.h"
#include "execution/PluginService.h"
#include "infra/identity/Uuid.h"
#include "node/NodeService.h"
#include "node/NodeSession.h"
#include "projection/RuntimeDb.h"
#include "support/ExecutionFixture.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;

class NodeSessionTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_path = std::filesystem::temp_directory_path() / ("dcp-node-session-" + GenerateUuidV4());
        std::filesystem::create_directories(m_path);
        m_db = std::make_unique<RuntimeDb>(RuntimeDbOptions{m_path / "runtime.db", "platform"});
        ASSERT_EQ(m_db->Initialize(getpid()), RuntimeDbInitResult::kReady);
        m_nodes = std::make_unique<NodeService>(NodeServiceOptions{});
        PluginInstanceAdvertisement registration;
        registration.instanceId = test::kTestInstanceId;
        registration.instanceName = "会话恢复测试";
        registration.rpcEndpoint = "127.0.0.1:9201";
        registration.advertisement.definition = test::TestDescriptor();
        ASSERT_TRUE(m_directory.RegisterPlugin(test::EnabledRegistration(registration)).IsSuccess());
        NodeSessionPorts ports;
        ports.registerNode =
            [this](const NodeSessionIdentity& identity, std::uint32_t capacity) -> std::optional<std::string> {
            ++m_registrations;
            if (!m_nodes->RegisterNode(identity.endpoint, identity.instanceId, capacity).accepted) {
                return std::nullopt;
            }
            return m_controlId;
        };
        ports.heartbeat = [this](const NodeSessionIdentity& identity) { return m_nodes->TouchNode(identity); };
        ports.report = [this](const NodePluginReport& report) {
            const auto previous = m_lastSequence.exchange(report.reportSequence);
            EXPECT_GT(report.reportSequence, previous);
            if (m_dropOnReport.exchange(false)) {
                m_nodes->InvalidateSession({m_identity.endpoint, m_identity.instanceId});
            }
            return m_nodes->ApplyReleaseReport(report).accepted;
        };
        m_session = std::make_unique<NodeSession>(NodeSessionOptions{m_identity, 1, 20ms}, std::move(ports));
        ASSERT_TRUE(m_session->Start([this] { return m_plugins.InstanceAdvertisements(); }));
        ASSERT_TRUE(WaitFor([this] { return !m_nodes->ListPluginPublications().empty(); }));
    }
    void TearDown() override
    {
        m_session.reset();
        m_nodes.reset();
        m_db.reset();
        std::filesystem::remove_all(m_path);
    }
    template <typename TPredicate>
    bool WaitFor(TPredicate predicate)
    {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!predicate() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        return predicate();
    }
    std::filesystem::path m_path;
    std::unique_ptr<RuntimeDb> m_db;
    std::unique_ptr<NodeService> m_nodes;
    NodeSessionIdentity m_identity{"127.0.0.1:9200", GenerateUuidV4()};
    std::string m_controlId = GenerateUuidV4();
    std::atomic<int> m_registrations{0};
    std::atomic<std::uint64_t> m_lastSequence{0};
    std::atomic<bool> m_dropOnReport{false};
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory};
    std::unique_ptr<NodeSession> m_session;
};

TEST_F(NodeSessionTest, RecoveryKeepsSameIdentitySequenceAndBorrowedCapacityWithoutExecutionReplay)
{
    auto reserved = m_nodes->ReserveNode(test::TestSelection(), 0);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(reserved));
    std::optional<NodeReservation> retained(std::move(std::get<NodeReservation>(reserved)));
    const auto firstSequence = m_lastSequence.load();
    const auto firstRegistrations = m_registrations.load();
    ASSERT_TRUE(m_nodes->InvalidateSession(retained->Target()));
    ASSERT_TRUE(WaitFor([&] {
        return m_registrations > firstRegistrations && m_lastSequence > firstSequence &&
               !m_nodes->ListPluginPublications().empty();
    }));
    EXPECT_EQ(m_session->InstanceId(), m_identity.instanceId);
    EXPECT_EQ(m_session->ControlInstanceId(), m_controlId);
    EXPECT_EQ(std::get<ReserveFailure>(m_nodes->ReserveNode(test::TestSelection(), 0)), ReserveFailure::kCapacity);
    EXPECT_FALSE(m_nodes->InvalidateSession({m_identity.endpoint, GenerateUuidV4()}));
    retained.reset();
    EXPECT_TRUE(std::holds_alternative<NodeReservation>(m_nodes->ReserveNode(test::TestSelection(), 0)));
}

TEST_F(NodeSessionTest, ReportRejectionRecoversRegistrationAndResendsCompleteInstances)
{
    const auto registrations = m_registrations.load();
    PluginInstanceAdvertisement replacement;
    replacement.instanceId = test::kReplacementInstanceId;
    replacement.instanceName = "替换实例";
    replacement.rpcEndpoint = "127.0.0.1:9201";
    replacement.advertisement.definition = test::TestDescriptor();
    ASSERT_TRUE(m_directory.RegisterPlugin(test::EnabledRegistration(replacement)).IsSuccess());
    m_dropOnReport = true;
    m_session->NotifyPluginsChanged();
    ASSERT_TRUE(WaitFor([&] { return m_registrations > registrations && !m_nodes->ListPluginPublications().empty(); }));
    auto reserved = m_nodes->ReserveNode(test::TestSelection(), 0);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(reserved));
    EXPECT_EQ(std::get<NodeReservation>(reserved).Target().pluginInstanceId, test::kReplacementInstanceId);
}

TEST(NodeSessionSynchronizationTest, UnsweptSameUuidRecoveryRepublishesControlRouteWithoutUnrelatedChanges)
{
    std::atomic<std::int64_t> elapsed{0};
    PluginDirectoryOptions directoryOptions;
    directoryOptions.heartbeatTimeout = 10ms;
    directoryOptions.clockNow = [&] { return node_execution::TimePoint{} + std::chrono::milliseconds(elapsed.load()); };
    PluginDirectory directory(directoryOptions);
    NodeServiceOptions nodeOptions;
    nodeOptions.heartbeatTimeout = 1h;
    nodeOptions.clockNow = directoryOptions.clockNow;
    NodeService nodes(nodeOptions);
    const NodeSessionIdentity identity{"127.0.0.1:9200", GenerateUuidV4()};
    const auto controlId = GenerateUuidV4();
    std::atomic<int> registrations{0};
    std::atomic<int> reports{0};
    std::promise<void> initialReport;
    std::promise<void> withdrawnReport;
    std::promise<void> recoveredReport;
    NodeSessionPorts ports;
    ports.registerNode = [&](const auto& session, auto capacity) -> std::optional<std::string> {
        ++registrations;
        if (!nodes.RegisterNode(session.endpoint, session.instanceId, capacity).accepted) {
            return std::nullopt;
        }
        return controlId;
    };
    ports.heartbeat = [&](const auto& session) { return nodes.TouchNode(session); };
    ports.report = [&](const NodePluginReport& report) {
        const auto applied = nodes.ApplyReleaseReport(report);
        EXPECT_TRUE(applied.accepted) << applied.message;
        if (!applied.accepted) {
            return false;
        }
        switch (++reports) {
            case 1:
                initialReport.set_value();
                break;
            case 2:
                withdrawnReport.set_value();
                break;
            case 3:
                recoveredReport.set_value();
                break;
            default:
                ADD_FAILURE() << "插件恢复不应触发额外完整报告";
                break;
        }
        return true;
    };
    NodeSession* reportingSession = nullptr;
    int changes = 0;
    PluginServiceOptions serviceOptions;
    serviceOptions.pluginsChangedCallback = [&] {
        ++changes;
        reportingSession->NotifyPluginsChanged();
    };
    PluginService plugins(serviceOptions, directory);
    // 一小时的心跳等待不会产生补偿报告；后续报告只能来自正式插件变化通知。
    NodeSession session({identity, 2, 1h}, std::move(ports));
    reportingSession = &session;
    PluginInstanceAdvertisement first;
    first.instanceId = test::kTestInstanceId;
    first.instanceName = "同 UUID 恢复实例";
    first.rpcEndpoint = "127.0.0.1:9201";
    first.advertisement.definition = test::TestDescriptor();
    first.advertisement.definition.limits.maxRunning = 1;
    first.advertisement.definition.limits.maxQueued = 0;
    first = test::EnabledRegistration(std::move(first));
    ASSERT_TRUE(plugins.RegisterPlugin(first).IsChanged());
    ASSERT_TRUE(session.Start([&] { return plugins.InstanceAdvertisements(); }));
    ASSERT_EQ(initialReport.get_future().wait_for(2s), std::future_status::ready);
    auto localCredit = plugins.ReserveTarget(test::TestSelection(), 0);
    ASSERT_TRUE(localCredit);
    auto reserved = nodes.ReserveNode(test::TestSelection(), 0);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(reserved));
    std::optional<NodeReservation> controlCredit(std::get<NodeReservation>(std::move(reserved)));

    elapsed.store(10);
    EXPECT_FALSE(plugins.Touch({first.rpcEndpoint, first.instanceId}));
    auto other = first;
    other.instanceId = test::kReplacementInstanceId;
    other.instanceName = "触发撤销报告的独立插件";
    other.rpcEndpoint = "127.0.0.1:9202";
    other.advertisement.definition.release.pluginId = "test.other";
    ASSERT_TRUE(plugins.RegisterPlugin(std::move(other)).IsChanged());
    ASSERT_EQ(withdrawnReport.get_future().wait_for(2s), std::future_status::ready);
    const auto withdrawn = nodes.ReserveNode(test::TestSelection(), 0);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(withdrawn));
    EXPECT_EQ(std::get<ReserveFailure>(withdrawn), ReserveFailure::kNotFound);

    ASSERT_TRUE(plugins.RegisterPlugin(first).IsChanged());
    ASSERT_EQ(recoveredReport.get_future().wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(plugins.ReserveTarget(test::TestSelection(), 0));
    const auto stillReserved = nodes.ReserveNode(test::TestSelection(), 0);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(stillReserved));
    EXPECT_EQ(std::get<ReserveFailure>(stillReserved), ReserveFailure::kCapacity);
    localCredit.reset();
    EXPECT_TRUE(plugins.ReserveTarget(test::TestSelection(), 0));
    controlCredit.reset();
    auto recovered = nodes.ReserveNode(test::TestSelection(), 0);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(recovered));
    EXPECT_EQ(std::get<NodeReservation>(recovered).Target().pluginInstanceId, first.instanceId);
    session.Stop();
    EXPECT_EQ(registrations.load(), 1);
    EXPECT_EQ(reports.load(), 3);
    EXPECT_EQ(changes, 3);
}

TEST(NodeSessionSynchronizationTest, SuppressesEqualReportsButPublishesChangedInstanceMetadata)
{
    std::mutex snapshotMutex;
    std::vector<PluginInstanceAdvertisement> snapshot{test::AdvertisePlugin(test::TestDescriptor(), "node")};
    std::promise<void> firstReport;
    std::promise<void> duplicateSnapshot;
    std::promise<void> renamedReport;
    std::atomic<int> reports{0};
    int captures = 0;
    const auto controlId = GenerateUuidV4();
    NodeSessionPorts ports;
    ports.registerNode = [controlId](const auto&, auto) -> std::optional<std::string> { return controlId; };
    ports.heartbeat = [](const auto&) { return true; };
    ports.report = [&](const NodePluginReport& report) {
        if (++reports == 1) {
            firstReport.set_value();
        }
        if (report.instances.front().instanceName == "更新展示名") {
            renamedReport.set_value();
        }
        return true;
    };
    NodeSession session({{"127.0.0.1:9200", GenerateUuidV4()}, 1, 20ms}, std::move(ports));
    ASSERT_TRUE(session.Start([&] {
        std::lock_guard<std::mutex> lock(snapshotMutex);
        auto captured = snapshot;
        if (++captures == 2) {
            duplicateSnapshot.set_value();
        }
        return captured;
    }));
    ASSERT_EQ(firstReport.get_future().wait_for(2s), std::future_status::ready);
    session.NotifyPluginsChanged();
    ASSERT_EQ(duplicateSnapshot.get_future().wait_for(2s), std::future_status::ready);
    {
        std::lock_guard<std::mutex> lock(snapshotMutex);
        snapshot.front().instanceName = "更新展示名";
    }
    session.NotifyPluginsChanged();
    EXPECT_EQ(renamedReport.get_future().wait_for(2s), std::future_status::ready);
    session.Stop();
    EXPECT_EQ(reports.load(), 2);
}

TEST(NodeSessionSynchronizationTest, ConcurrentStopDuringRegistrationPreventsBackgroundPublication)
{
    PluginDirectory directory;
    PluginService plugins{{}, directory};
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    std::atomic<int> reports{0};
    const auto controlId = GenerateUuidV4();
    NodeSessionPorts ports;
    ports.registerNode = [&](const auto&, auto) -> std::optional<std::string> {
        entered.set_value();
        released.wait();
        return controlId;
    };
    ports.heartbeat = [](const auto&) { return true; };
    ports.report = [&](const auto&) {
        ++reports;
        return true;
    };
    NodeSession session({{"127.0.0.1:9200", GenerateUuidV4()}, 1, 20ms}, std::move(ports));
    auto starting = std::async(std::launch::async, [&] {
        return session.Start([&plugins] { return plugins.InstanceAdvertisements(); });
    });
    EXPECT_EQ(entered.get_future().wait_for(1s), std::future_status::ready);
    auto stopping = std::async(std::launch::async, [&] { session.Stop(); });
    EXPECT_EQ(stopping.wait_for(20ms), std::future_status::timeout);
    release.set_value();
    EXPECT_FALSE(starting.get());
    stopping.get();
    EXPECT_EQ(reports.load(), 0);
    EXPECT_FALSE(session.Start([&plugins] { return plugins.InstanceAdvertisements(); }));
}

TEST(NodeSessionSynchronizationTest, ConcurrentStopsWaitForSameReportAndIgnoreDirtyNotifications)
{
    PluginDirectory directory;
    PluginService plugins{{}, directory};
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    const auto controlId = GenerateUuidV4();
    NodeSessionPorts ports;
    ports.registerNode = [controlId](const auto&, auto) -> std::optional<std::string> { return controlId; };
    ports.heartbeat = [](const auto&) { return true; };
    ports.report = [&](const auto&) {
        entered.set_value();
        released.wait();
        return true;
    };
    NodeSession session({{"127.0.0.1:9200", GenerateUuidV4()}, 1, 20ms}, std::move(ports));
    ASSERT_TRUE(session.Start([&plugins] { return plugins.InstanceAdvertisements(); }));
    EXPECT_EQ(entered.get_future().wait_for(1s), std::future_status::ready);
    auto first = std::async(std::launch::async, [&] { session.Stop(); });
    EXPECT_EQ(first.wait_for(20ms), std::future_status::timeout);
    auto second = std::async(std::launch::async, [&] { session.Stop(); });
    session.NotifyPluginsChanged();
    EXPECT_EQ(second.wait_for(20ms), std::future_status::timeout);
    release.set_value();
    first.get();
    second.get();
    EXPECT_TRUE(session.ControlInstanceId().empty());
    EXPECT_FALSE(session.Start([&plugins] { return plugins.InstanceAdvertisements(); }));
}
}  // namespace
}  // namespace dcp

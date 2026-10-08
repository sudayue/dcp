#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <thread>
#include <variant>

#include <gtest/gtest.h>
#include <unistd.h>

#include "../../support/ExecutionFixture.h"
#include "Identity/Uuid.h"
#include "runtime/execution/PluginService.h"
#include "runtime/node/NodeSession.h"
#include "runtime/node/WorkerService.h"
#include "runtime/projection/RuntimeDb.h"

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
        m_nodes = std::make_unique<WorkerService>(WorkerServiceOptions{}, *m_db);
        worker::RegisterPluginCommand registration;
        registration.instanceId = test::kTestInstanceId;
        registration.instanceName = "会话恢复测试";
        registration.rpcEndpoint = "127.0.0.1:9201";
        registration.descriptor = test::TestDescriptor();
        ASSERT_TRUE(m_directory.ReplaceVerified(registration).IsSuccess());
        NodeSessionPorts ports;
        ports.registerNode = [this](const WorkerSession& identity, std::uint32_t capacity)
            -> std::optional<std::string> {
            ++m_registrations;
            if (!m_nodes->RegisterWorker(identity.endpoint, identity.instanceId, capacity).accepted) {
                return std::nullopt;
            }
            return m_controlId;
        };
        ports.heartbeat = [this](const WorkerSession& identity) { return m_nodes->TouchWorker(identity); };
        ports.report = [this](const WorkerPluginReport& report) {
            const auto previous = m_lastSequence.exchange(report.reportSequence);
            EXPECT_GT(report.reportSequence, previous);
            if (m_dropOnReport.exchange(false)) {
                m_nodes->InvalidateSession({m_identity.endpoint, m_identity.instanceId});
            }
            return m_nodes->ApplyReleaseReport(report).accepted;
        };
        m_session = std::make_unique<NodeSession>(NodeSessionOptions{m_identity, 1, 20ms}, std::move(ports));
        ASSERT_TRUE(m_session->Start(m_plugins));
        ASSERT_TRUE(WaitFor([this] { return !m_nodes->ListPluginDescriptors().empty(); }));
    }
    void TearDown() override
    {
        m_session.reset();
        m_nodes.reset();
        m_db.reset();
        std::filesystem::remove_all(m_path);
    }
    template <typename TPredicate> bool WaitFor(TPredicate predicate)
    {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!predicate() && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(1ms);
        }
        return predicate();
    }
    std::filesystem::path m_path;
    std::unique_ptr<RuntimeDb> m_db;
    std::unique_ptr<WorkerService> m_nodes;
    WorkerSession m_identity{"127.0.0.1:9200", GenerateUuidV4()};
    std::string m_controlId = GenerateUuidV4();
    std::atomic<int> m_registrations{0};
    std::atomic<int> m_executions{0};
    std::atomic<std::uint64_t> m_lastSequence{0};
    std::atomic<bool> m_dropOnReport{false};
    PluginDirectory m_directory;
    PluginService m_plugins{{}, m_directory, [this](auto, auto, auto, auto) { ++m_executions; }};
    std::unique_ptr<NodeSession> m_session;
};

TEST_F(NodeSessionTest, RecoveryKeepsSameIdentitySequenceAndBorrowedCapacityWithoutExecutionReplay)
{
    auto reserved = m_nodes->ReserveWorker(test::TestSelection(), 0, 1024);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(reserved));
    std::optional<WorkerReservation> retained(std::move(std::get<WorkerReservation>(reserved)));
    const auto firstSequence = m_lastSequence.load();
    const auto firstRegistrations = m_registrations.load();
    ASSERT_TRUE(m_nodes->InvalidateSession(retained->Target()));
    ASSERT_TRUE(WaitFor([&] {
        return m_registrations > firstRegistrations && m_lastSequence > firstSequence &&
               !m_nodes->ListPluginDescriptors().empty();
    }));
    EXPECT_EQ(m_session->InstanceId(), m_identity.instanceId);
    EXPECT_EQ(m_session->ControlInstanceId(), m_controlId);
    EXPECT_EQ(std::get<ReserveFailure>(m_nodes->ReserveWorker(test::TestSelection(), 0, 1024)), ReserveFailure::kUnavailable);
    EXPECT_FALSE(m_nodes->InvalidateSession({m_identity.endpoint, GenerateUuidV4()}));
    retained.reset();
    EXPECT_TRUE(std::holds_alternative<WorkerReservation>(m_nodes->ReserveWorker(test::TestSelection(), 0, 1024)));
    EXPECT_EQ(m_executions.load(), 0);
}

TEST_F(NodeSessionTest, ReportRejectionRecoversRegistrationAndResendsCompleteInstances)
{
    const auto registrations = m_registrations.load();
    worker::RegisterPluginCommand replacement;
    replacement.instanceId = test::kReplacementInstanceId;
    replacement.instanceName = "替换实例";
    replacement.rpcEndpoint = "127.0.0.1:9201";
    replacement.descriptor = test::TestDescriptor();
    ASSERT_TRUE(m_directory.ReplaceVerified(replacement).IsSuccess());
    m_dropOnReport = true;
    m_session->NotifyPluginsChanged();
    ASSERT_TRUE(WaitFor([&] { return m_registrations > registrations && !m_nodes->ListPluginDescriptors().empty(); }));
    auto reserved = m_nodes->ReserveWorker(test::TestSelection(), 0, 1024);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(reserved));
    EXPECT_EQ(std::get<WorkerReservation>(reserved).Target().pluginInstanceId, test::kReplacementInstanceId);
    EXPECT_EQ(m_executions.load(), 0);
}
}  // namespace
}  // namespace dcp

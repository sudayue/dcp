/**
 * @file NodeServiceTest.cpp
 * @brief Master Worker 状态权威测试
 */

#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <sqlite3.h>
#include <unistd.h>

#include "infra/memory/MemoryBudget.h"
#include "node/NodeRegistration.h"
#include "node/NodeService.h"
#include "projection/RuntimeDb.h"
#include "support/ExecutionFixture.h"
#include "support/PluginAdvertisementTestSupport.h"
#include "support/ProjectedNodeService.h"
#include "support/ScopeExit.h"

namespace dcp {
namespace {

PluginSelection Route(std::string_view value)
{
    return test::TestSelection("test.model." + std::string(value.substr(value.find_last_of('/') + 1)));
}

NodePluginReport MakeReport(
    const std::string& endpoint, const std::string& instanceId, std::int64_t pluginId = 7,
    const std::string& name = "测试模型"
)
{
    static std::atomic<std::uint64_t> sequence{0};
    NodePluginReport report;
    report.reportSequence = ++sequence;
    report.session = {endpoint, instanceId};
    auto descriptor = test::TestDescriptor("test.model." + std::to_string(pluginId));
    descriptor.displayName = name;
    descriptor.publishedLimits.maxActiveExecutions = 4;
    report.instances.push_back(test::AdvertisePlugin(std::move(descriptor), instanceId));
    return report;
}

class NodeServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_dbPath = std::filesystem::temp_directory_path() / ("dcp_worker_service_" + std::to_string(getpid()) + ".db");
        std::filesystem::remove(m_dbPath);
        m_runtimeDb = std::make_unique<RuntimeDb>(RuntimeDbOptions{m_dbPath, "master"});
        ASSERT_EQ(RuntimeDbInitResult::kReady, m_runtimeDb->Initialize(getpid()));
    }

    void TearDown() override
    {
        m_runtimeDb.reset();
        std::filesystem::remove(m_dbPath);
    }

    std::filesystem::path m_dbPath;
    std::unique_ptr<RuntimeDb> m_runtimeDb;
};

TEST_F(NodeServiceTest, SharedDirectoryReportKeepsBudgetThroughSnapshotAndOldReservationTail)
{
    auto budget = std::make_shared<memory::MemoryBudget>(128 * 1024);
    NodeServiceOptions options;
    options.memoryBudget = budget;
    NodeService service(options);
    const std::string endpoint = "127.0.0.1:19001";
    ASSERT_TRUE(service.RegisterNode(endpoint, "old", 2).accepted);
    auto report = MakeReport(endpoint, "old");
    ASSERT_TRUE(service.ApplyReleaseReport(report).accepted);
    const auto resident = budget->Snapshot().usedBytes;
    ASSERT_GT(resident, 0U);
    auto snapshot = service.CaptureSnapshot();
    EXPECT_EQ(budget->Snapshot().usedBytes, resident);
    auto reserved = service.ReserveNode(test::TestSelection("test.model.7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(reserved));
    std::optional<NodeReservation> credit(std::get<NodeReservation>(std::move(reserved)));
    EXPECT_TRUE(service.InvalidateSession({endpoint, "old"}));
    EXPECT_EQ(budget->Snapshot().usedBytes, resident);
    snapshot.clear();
    EXPECT_EQ(budget->Snapshot().usedBytes, resident);
    credit.reset();
    EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
}

TEST_F(NodeServiceTest, ReportBudgetFailurePreservesThePreviouslyCommittedDirectory)
{
    auto budget = std::make_shared<memory::MemoryBudget>(128 * 1024);
    NodeServiceOptions options;
    options.memoryBudget = budget;
    NodeService service(options);
    const std::string endpoint = "127.0.0.1:19001";
    ASSERT_TRUE(service.RegisterNode(endpoint, "node", 2).accepted);
    auto first = MakeReport(endpoint, "node");
    ASSERT_TRUE(service.ApplyReleaseReport(first).accepted);
    const auto resident = budget->Snapshot().usedBytes;
    auto blocker = budget->TryAcquire(budget->Limit() - resident);
    ASSERT_TRUE(blocker);
    auto second = MakeReport(endpoint, "node", 8);
    EXPECT_FALSE(service.ApplyReleaseReport(second).accepted);
    EXPECT_EQ(service.CaptureSnapshot().front().Instances(), first.instances);
    blocker.reset();
    ASSERT_TRUE(service.ApplyReleaseReport(second).accepted);
    EXPECT_EQ(service.CaptureSnapshot().front().Instances(), second.instances);
}

TEST_F(NodeServiceTest, RejectsNonPositiveOrUnboundedSweepInterval)
{
    for (const auto interval : {0LL, -1LL, 2147483648LL}) {
        NodeServiceOptions options;
        options.expirySweepInterval = std::chrono::milliseconds(interval);
        EXPECT_THROW(NodeService service(options), std::invalid_argument);
    }
}

TEST_F(NodeServiceTest, RegistrationCommitExceptionPreservesCurrentSessionAndAllowsRetry)
{
    bool rejectCommit = false;
    NodeServiceOptions options;
    options.clockNow = [&] {
        if (rejectCommit) {
            throw std::runtime_error("模拟登记提交失败");
        }
        return std::chrono::steady_clock::now();
    };
    NodeService service(options);
    const std::string endpoint = "127.0.0.1:19001";
    ASSERT_TRUE(service.RegisterNode(endpoint, "old", 2).accepted);
    NodeRegistration registration(service, [](const std::string&) { return NodeProbeResult{true, "new", 4, {}}; });
    std::future<NodeRegistrationResult> attempt;
    test::ScopeExit cleanup([&] {
        if (attempt.valid()) {
            test::RequireTestDrain(
                attempt.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "登记提交异常清理"
            );
        }
    });

    rejectCommit = true;
    attempt = std::async(std::launch::async, [&] { return registration.Register({endpoint, "new", 4}); });
    ASSERT_EQ(attempt.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_THROW(attempt.get(), std::runtime_error);
    rejectCommit = false;
    EXPECT_TRUE(service.IsCurrent({endpoint, "old"}));
    attempt = std::async(std::launch::async, [&] { return registration.Register({endpoint, "new", 4}); });
    ASSERT_EQ(attempt.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(attempt.get().accepted);
    EXPECT_TRUE(service.IsCurrent({endpoint, "new"}));
}

TEST_F(NodeServiceTest, RegistrationNotificationCanRegisterNextInstanceOnSameEndpoint)
{
    NodeRegistration* registration = nullptr;
    bool replaceOnNotification = true;
    bool replacementAccepted = false;
    const std::string endpoint = "127.0.0.1:19001";
    NodeServiceOptions options;
    options.directoryChangedCallback = [&] {
        if (replaceOnNotification) {
            replaceOnNotification = false;
            replacementAccepted = registration->Register({endpoint, "new", 4}).accepted;
        }
    };
    NodeService service(options);
    int probes = 0;
    NodeRegistration registrar(service, [&](const std::string&) {
        ++probes;
        return NodeProbeResult{true, probes == 1 ? "old" : "new", 4, {}};
    });
    registration = &registrar;

    EXPECT_TRUE(registrar.Register({endpoint, "old", 4}).accepted);
    EXPECT_TRUE(replacementAccepted);
    EXPECT_TRUE(service.IsCurrent({endpoint, "new"}));
    EXPECT_EQ(probes, 2);
}

TEST_F(NodeServiceTest, FailedOldProbeKeepsNewTicketAndDoesNotBlockAnotherEndpoint)
{
    const std::string endpoint = "127.0.0.1:19001";
    const std::string otherEndpoint = "127.0.0.1:19002";
    std::promise<void> oldEntered;
    auto oldObserved = oldEntered.get_future();
    std::promise<void> newEntered;
    auto newObserved = newEntered.get_future();
    std::promise<void> releaseOld;
    const auto oldReleased = releaseOld.get_future().share();
    std::promise<void> releaseNew;
    const auto newReleased = releaseNew.get_future().share();
    std::atomic<int> probes{0};
    NodeService service;
    NodeRegistration registration(service, [&](const std::string& probingEndpoint) -> NodeProbeResult {
        if (probingEndpoint == otherEndpoint) {
            return {true, "other", 4, {}};
        }
        if (++probes == 1) {
            oldEntered.set_value();
            oldReleased.wait();
            throw std::runtime_error("旧探测异常");
        }
        newEntered.set_value();
        newReleased.wait();
        return {true, "new", 4, {}};
    });
    std::future<NodeRegistrationResult> old;
    std::future<NodeRegistrationResult> newer;
    std::future<NodeRegistrationResult> other;
    bool oldPending = true;
    bool newPending = true;
    test::ScopeExit cleanup([&] {
        if (oldPending) {
            releaseOld.set_value();
        }
        if (newPending) {
            releaseNew.set_value();
        }
        if (old.valid()) {
            test::RequireTestDrain(old.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "旧节点探测");
        }
        if (newer.valid()) {
            test::RequireTestDrain(newer.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "新节点探测");
        }
        if (other.valid()) {
            test::RequireTestDrain(
                other.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "独立节点探测"
            );
        }
    });
    old = std::async(std::launch::async, [&] { return registration.Register({endpoint, "old", 4}); });
    ASSERT_EQ(oldObserved.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    other = std::async(std::launch::async, [&] { return registration.Register({otherEndpoint, "other", 4}); });
    ASSERT_EQ(other.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(other.get().accepted);
    EXPECT_TRUE(service.IsCurrent({otherEndpoint, "other"}));
    newer = std::async(std::launch::async, [&] { return registration.Register({endpoint, "new", 4}); });
    ASSERT_EQ(newObserved.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    oldPending = false;
    releaseOld.set_value();
    ASSERT_EQ(old.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    const auto oldResult = old.get();
    EXPECT_FALSE(oldResult.accepted);
    EXPECT_EQ(oldResult.message, "Worker Probe 异常：旧探测异常");
    newPending = false;
    releaseNew.set_value();
    ASSERT_EQ(newer.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_TRUE(newer.get().accepted);
    EXPECT_TRUE(service.IsCurrent({endpoint, "new"}));
    EXPECT_EQ(service.NodeCount(), 2U);
}

TEST_F(NodeServiceTest, FailedNewProbeDoesNotAllowOlderProbeToCommitAfterItsTicketWasRemoved)
{
    for (const bool throwDuringNewProbe : {false, true}) {
        SCOPED_TRACE(throwDuringNewProbe);
        const std::string endpoint = "127.0.0.1:19001";
        std::promise<void> oldEntered;
        auto oldObserved = oldEntered.get_future();
        std::promise<void> releaseOld;
        const auto oldReleased = releaseOld.get_future().share();
        std::atomic<int> probes{0};
        NodeService service;
        NodeRegistration registration(service, [&](const std::string&) -> NodeProbeResult {
            if (++probes == 1) {
                oldEntered.set_value();
                oldReleased.wait();
                return {true, "old", 4, {}};
            }
            if (throwDuringNewProbe) {
                throw std::runtime_error("新探测异常");
            }
            return {false, {}, 0, "新探测拒绝"};
        });
        auto old = std::async(std::launch::async, [&] { return registration.Register({endpoint, "old", 4}); });
        bool oldPending = true;
        test::ScopeExit cleanup([&] {
            if (oldPending) {
                releaseOld.set_value();
            }
            if (old.valid()) {
                test::RequireTestDrain(
                    old.wait_for(std::chrono::seconds(2)) == std::future_status::ready, "已被取代的旧探测"
                );
            }
        });
        ASSERT_EQ(oldObserved.wait_for(std::chrono::seconds(2)), std::future_status::ready);
        const auto rejected = registration.Register({endpoint, "new", 4});
        EXPECT_FALSE(rejected.accepted);
        EXPECT_EQ(rejected.message, throwDuringNewProbe ? "Worker Probe 异常：新探测异常" : "新探测拒绝");
        oldPending = false;
        releaseOld.set_value();
        ASSERT_EQ(old.wait_for(std::chrono::seconds(2)), std::future_status::ready);
        const auto superseded = old.get();
        EXPECT_FALSE(superseded.accepted);
        EXPECT_EQ(superseded.message, "Worker 注册已被更新实例取代");
        EXPECT_EQ(service.NodeCount(), 0U);
    }
}

TEST_F(NodeServiceTest, ReservationSurvivesOwnerAndMoveAssignment)
{
    std::optional<NodeReservation> reservation;
    {
        test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
        auto& service = serviceFixture.Nodes();
        ASSERT_TRUE(service.RegisterNode("localhost:9000", "old", 2).accepted);
        ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("localhost:9000", "old")).accepted);
        auto first = service.ReserveNode(Route("model/7"), 1);
        auto second = service.ReserveNode(Route("model/7"), 1);
        reservation.emplace(std::get<NodeReservation>(std::move(first)));
        *reservation = std::get<NodeReservation>(std::move(second));
        EXPECT_TRUE(std::holds_alternative<NodeReservation>(service.ReserveNode(Route("model/7"), 1)));
    }
    EXPECT_EQ("old", reservation->Target().nodeInstanceId);
    reservation.reset();
}

TEST_F(NodeServiceTest, ProjectionWriteFailureDoesNotChangeBusinessRouting)
{
    sqlite3* external = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &external));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "DROP TABLE worker_runtime", nullptr, nullptr, nullptr));
    ASSERT_EQ(SQLITE_OK, sqlite3_close(external));
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    EXPECT_TRUE(service.RegisterNode("worker-a", "instance-a", 2).accepted);
    // Schema 故障将由后台对账修复；注册应答不等待 SQLite。
    EXPECT_TRUE(serviceFixture.Projection().Wait(std::chrono::seconds(2)));
    EXPECT_TRUE(m_runtimeDb->IsAvailable());
    EXPECT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);
    EXPECT_TRUE(std::holds_alternative<NodeReservation>(service.ReserveNode(Route("model/7"), 1)));
}

TEST_F(NodeServiceTest, RegistrationReplacesEndpointOwner)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 2).accepted);
    const auto replacement = service.RegisterNode("worker-a", "instance-b", 3);

    ASSERT_TRUE(replacement.accepted);
    if (!replacement.replacedSession) {
        FAIL() << "替换注册丢失旧会话信息";
        return;
    }
    EXPECT_EQ("instance-a", replacement.replacedSession->instanceId);
    EXPECT_FALSE(service.TouchNode({"worker-a", "instance-a"}));
    EXPECT_TRUE(service.TouchNode({"worker-a", "instance-b"}));
}

TEST_F(NodeServiceTest, PluginReportDrivesReservationAndCapacity)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);

    auto first = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(first));
    EXPECT_EQ("worker-a", std::get<NodeReservation>(first).Target().endpoint);
    const auto full = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(full));
    EXPECT_EQ(ReserveFailure::kCapacity, std::get<ReserveFailure>(full));
    first = ReserveFailure::kUnavailable;
    EXPECT_TRUE(std::holds_alternative<NodeReservation>(service.ReserveNode(Route("model/7"), 1)));
}

TEST_F(NodeServiceTest, ConcurrentReservationsNeverExceedCapacity)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 4).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);

    std::atomic<bool> start{false};
    std::atomic<int> attempted{0};
    std::atomic<int> reserved{0};
    std::vector<std::thread> callers;
    for (int i = 0; i < 16; ++i) {
        callers.emplace_back([&]() {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            auto result = service.ReserveNode(Route("model/7"), 1);
            attempted.fetch_add(1, std::memory_order_release);
            if (std::holds_alternative<NodeReservation>(result)) {
                reserved.fetch_add(1, std::memory_order_relaxed);
                while (attempted.load(std::memory_order_acquire) != 16) {
                    std::this_thread::yield();
                }
            }
        });
    }
    start.store(true, std::memory_order_release);
    for (auto& caller : callers) {
        caller.join();
    }

    EXPECT_EQ(4, reserved.load(std::memory_order_relaxed));
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(service.ReserveNode(Route("model/7"), 1)));
}

TEST_F(NodeServiceTest, OldReservationReleasesOnlyItsOwnSlot)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-old", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-old")).accepted);
    auto oldReservation = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(oldReservation));

    // 同一 endpoint 由新实例替换后，旧实例 slot 不再参与调度。
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-new", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-new")).accepted);
    ASSERT_TRUE(service.RegisterNode("worker-b", "instance-b", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-b", "instance-b")).accepted);

    auto first = service.ReserveNode(Route("model/7"), 1);
    auto second = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(first));
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(second));

    // 释放旧 reservation 不得误减新实例 slot：两个新 slot 均满载，再次预留应失败。
    oldReservation = ReserveFailure::kUnavailable;
    const auto overflow = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(overflow));
    EXPECT_EQ(ReserveFailure::kCapacity, std::get<ReserveFailure>(overflow));
}

TEST_F(NodeServiceTest, ReservationDistinguishesMissingRoute)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);

    const auto missing = service.ReserveNode(Route("model/99"), 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(missing));
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(missing));
}

TEST_F(NodeServiceTest, PluginReportReplacementAndClearUpdateRouteIndex)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 7)).accepted);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(service.ReserveNode(Route("model/7"), 1)));

    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 8)).accepted);
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(service.ReserveNode(Route("model/7"), 1)));
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(service.ReserveNode(Route("model/8"), 1)));

    auto emptyReport = MakeReport("worker-a", "instance-a");
    emptyReport.instances.clear();
    ASSERT_TRUE(service.ApplyReleaseReport(emptyReport).accepted);
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(service.ReserveNode(Route("model/8"), 1)));
}

TEST_F(NodeServiceTest, EqualLoadUsesEndpointRoundRobinAndCapacityUsesNormalizedLoad)
{
    test::ProjectedNodeService equalServiceFixture({}, *m_runtimeDb);
    auto& equalService = equalServiceFixture.Nodes();
    for (const auto& endpoint : {"worker-a", "worker-b"}) {
        ASSERT_TRUE(equalService.RegisterNode(endpoint, endpoint, 2).accepted);
        ASSERT_TRUE(equalService.ApplyReleaseReport(MakeReport(endpoint, endpoint)).accepted);
    }
    std::string firstEndpoint;
    {
        auto first = equalService.ReserveNode(Route("model/7"), 1);
        ASSERT_TRUE(std::holds_alternative<NodeReservation>(first));
        firstEndpoint = std::get<NodeReservation>(first).Target().endpoint;
    }
    auto second = equalService.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(second));
    EXPECT_EQ("worker-a", firstEndpoint);
    EXPECT_EQ("worker-b", std::get<NodeReservation>(second).Target().endpoint);

    test::ProjectedNodeService normalizedServiceFixture({}, *m_runtimeDb);
    auto& normalizedService = normalizedServiceFixture.Nodes();
    ASSERT_TRUE(normalizedService.RegisterNode("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(normalizedService.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);
    ASSERT_TRUE(normalizedService.RegisterNode("worker-b", "instance-b", 2).accepted);
    ASSERT_TRUE(normalizedService.ApplyReleaseReport(MakeReport("worker-b", "instance-b")).accepted);
    auto first = normalizedService.ReserveNode(Route("model/7"), 1);
    auto secondNormalized = normalizedService.ReserveNode(Route("model/7"), 1);
    auto third = normalizedService.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(first));
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(secondNormalized));
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(third));
    EXPECT_EQ("worker-a", std::get<NodeReservation>(first).Target().endpoint);
    EXPECT_EQ("worker-b", std::get<NodeReservation>(secondNormalized).Target().endpoint);
    EXPECT_EQ("worker-b", std::get<NodeReservation>(third).Target().endpoint);
}

TEST_F(NodeServiceTest, UnsweptExpiredWorkerIsIgnoredByRouteIndex)
{
    auto now = std::chrono::steady_clock::now();
    NodeServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    test::ProjectedNodeService serviceFixture(options, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);

    now += std::chrono::milliseconds(11);
    const auto result = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(result));
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(result));
    EXPECT_EQ(1U, service.ExpireSessions());
}

TEST_F(NodeServiceTest, StalePluginReportCannotOverwriteNewInstance)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-new", 1).accepted);

    const auto stale = service.ApplyReleaseReport(MakeReport("worker-a", "instance-old"));
    EXPECT_FALSE(stale.accepted);
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(service.ListPluginPublications()).empty());
}

TEST_F(NodeServiceTest, ReleaseDiscoveryAndContractConflictUseCompleteIdentity)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 2).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 7, "模型A")).accepted);
    ASSERT_TRUE(service.RegisterNode("worker-b", "instance-b", 2).accepted);
    EXPECT_TRUE(service.ApplyReleaseReport(MakeReport("worker-b", "instance-b", 7, "模型B")).accepted);
    auto conflicting = MakeReport("worker-b", "instance-b", 7);
    conflicting.instances.front().advertisement.contract.release.version += "+other";
    EXPECT_FALSE(service.ApplyReleaseReport(conflicting).accepted);
    const auto plugins = std::get<std::vector<dcp::AvailablePluginPublication>>(service.ListPluginPublications());
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("test.model.7", plugins.front().release.pluginId);
}

TEST_F(NodeServiceTest, ConditionalInvalidationPreservesReplacement)
{
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-new", 1).accepted);

    EXPECT_FALSE(service.InvalidateSession({"worker-a", "instance-old"}));
    EXPECT_TRUE(service.HasNode("worker-a"));
    EXPECT_TRUE(service.InvalidateSession({"worker-a", "instance-new"}));
    EXPECT_FALSE(service.HasNode("worker-a"));
}

TEST_F(NodeServiceTest, ExpiryUsesHeartbeatOfCurrentInstance)
{
    auto now = std::chrono::steady_clock::now();
    NodeServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    test::ProjectedNodeService serviceFixture(options, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);

    now += std::chrono::milliseconds(11);
    EXPECT_EQ(1U, service.ExpireSessions());
    EXPECT_FALSE(service.HasNode("worker-a"));
}

TEST_F(NodeServiceTest, SelectionReplacementReportsAndExpiryRemainAtomicUnderConcurrency)
{
    std::atomic<std::int64_t> nowMilliseconds{0};
    NodeServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(5);
    options.clockNow = [&nowMilliseconds]() {
        return NodeServiceTimePoint{} + std::chrono::milliseconds(nowMilliseconds.load(std::memory_order_acquire));
    };
    test::ProjectedNodeService serviceFixture(options, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-initial", 2).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-initial", 7)).accepted);

    std::atomic<bool> updateFinished{false};
    std::atomic<bool> invalidSelection{false};
    std::atomic<int> successfulReports{0};
    std::atomic<int> successfulReservations{0};
    std::atomic<int> expiredSessions{0};
    std::atomic<int> sweepPasses{0};

    std::thread updater([&]() {
        for (int iteration = 0; iteration < 300; ++iteration) {
            if (iteration % 10 == 0) {
                const int previousSweepPasses = sweepPasses.load(std::memory_order_acquire);
                nowMilliseconds.fetch_add(6, std::memory_order_acq_rel);
                while (sweepPasses.load(std::memory_order_acquire) <= previousSweepPasses) {
                    std::this_thread::yield();
                }
            } else {
                nowMilliseconds.fetch_add(1, std::memory_order_acq_rel);
            }
            const std::string instanceId = "instance-" + std::to_string(iteration);
            if (!service.RegisterNode("worker-a", instanceId, 2).accepted) {
                invalidSelection.store(true, std::memory_order_release);
                break;
            }
            const auto report = MakeReport("worker-a", instanceId, iteration % 2 == 0 ? 7 : 8);
            if (!service.ApplyReleaseReport(report).accepted) {
                invalidSelection.store(true, std::memory_order_release);
                break;
            }
            successfulReports.fetch_add(1, std::memory_order_relaxed);
            if (iteration == 0) {
                while (successfulReservations.load(std::memory_order_acquire) == 0) {
                    std::this_thread::yield();
                }
            }
        }
        updateFinished.store(true, std::memory_order_release);
    });
    std::thread selector([&]() {
        while (!updateFinished.load(std::memory_order_acquire)) {
            for (const auto& routeKey : {Route("model/7"), Route("model/8")}) {
                auto result = service.ReserveNode(routeKey, 1);
                if (std::holds_alternative<NodeReservation>(result) &&
                    std::get<NodeReservation>(result).Target().endpoint != "worker-a") {
                    invalidSelection.store(true, std::memory_order_release);
                }
                if (std::holds_alternative<NodeReservation>(result)) {
                    successfulReservations.fetch_add(1, std::memory_order_release);
                }
            }
        }
    });
    std::thread sweeper([&]() {
        while (!updateFinished.load(std::memory_order_acquire)) {
            expiredSessions.fetch_add(static_cast<int>(service.ExpireSessions()), std::memory_order_relaxed);
            sweepPasses.fetch_add(1, std::memory_order_release);
        }
    });

    updater.join();
    selector.join();
    sweeper.join();
    EXPECT_FALSE(invalidSelection.load(std::memory_order_acquire));
    EXPECT_EQ(300, successfulReports.load(std::memory_order_relaxed));
    EXPECT_GT(successfulReservations.load(std::memory_order_relaxed), 0);
    EXPECT_GT(expiredSessions.load(std::memory_order_relaxed), 0);

    const std::string finalInstance = "instance-final";
    ASSERT_TRUE(service.RegisterNode("worker-a", finalInstance, 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", finalInstance, 7)).accepted);
    EXPECT_TRUE(std::holds_alternative<NodeReservation>(service.ReserveNode(Route("model/7"), 1)));

    nowMilliseconds.fetch_add(6, std::memory_order_acq_rel);
    service.ExpireSessions();
    const auto expired = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(expired));
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(expired));
}

TEST_F(NodeServiceTest, SessionRemovedCallbackCarriesOldInstanceIdentity)
{
    // DCP-05：实例替换、显式失效、心跳过期三条路径均需发出移除事件，
    // 且携带的是**被移除实例**的身份，否则装配层无法按旧身份清客户端缓存
    auto now = std::chrono::steady_clock::now();
    NodeServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    std::vector<NodeSessionIdentity> removedSessions;
    options.sessionRemovedCallback = [&removedSessions](const NodeSessionIdentity& session) {
        removedSessions.push_back(session);
    };
    test::ProjectedNodeService serviceFixture(options, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();

    // 路径一：实例替换 —— 通知携带被替换的旧身份，而不是新身份
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);
    EXPECT_TRUE(removedSessions.empty());
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-b", 1).accepted);
    ASSERT_EQ(1U, removedSessions.size());
    EXPECT_EQ("worker-a", removedSessions.back().endpoint);
    EXPECT_EQ("instance-a", removedSessions.back().instanceId);

    // 路径二：显式失效
    EXPECT_TRUE(service.InvalidateSession({"worker-a", "instance-b"}));
    ASSERT_EQ(2U, removedSessions.size());
    EXPECT_EQ("instance-b", removedSessions.back().instanceId);

    // 失配身份不得发出事件（否则迟到事件会误删新实例的缓存）
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-c", 1).accepted);
    EXPECT_FALSE(service.InvalidateSession({"worker-a", "instance-stale"}));
    ASSERT_EQ(2U, removedSessions.size());

    // 路径三：心跳过期（worker-a/instance-c 与 worker-c/instance-x 均在旧时刻注册，同时过期）
    ASSERT_TRUE(service.RegisterNode("worker-c", "instance-x", 1).accepted);
    now += std::chrono::milliseconds(11);
    EXPECT_EQ(2U, service.ExpireSessions());
    ASSERT_EQ(4U, removedSessions.size());
    // 过期批内的顺序取决于目录容器迭代序，故按集合断言而不假定先后
    const std::set<std::pair<std::string, std::string>> expiredIdentities{
        {removedSessions[2].endpoint, removedSessions[2].instanceId},
        {removedSessions[3].endpoint, removedSessions[3].instanceId}
    };
    EXPECT_EQ(1U, expiredIdentities.count({"worker-a", "instance-c"}));
    EXPECT_EQ(1U, expiredIdentities.count({"worker-c", "instance-x"}));
    EXPECT_FALSE(service.HasNode("worker-a"));
    EXPECT_FALSE(service.HasNode("worker-c"));
}

TEST_F(NodeServiceTest, MissingSessionRemovedCallbackIsSafe)
{
    // 未装配回调时三条路径均不得报错，保持向后兼容
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);
    EXPECT_TRUE(service.RegisterNode("worker-a", "instance-b", 1).accepted);
    EXPECT_TRUE(service.InvalidateSession({"worker-a", "instance-b"}));
    EXPECT_EQ(0U, service.ExpireSessions());
}

TEST_F(NodeServiceTest, LockedProjectionDoesNotDelayControlAndLatestRemovalEventuallyConverges)
{
    sqlite3* external = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &external));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr));
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    const auto started = std::chrono::steady_clock::now();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 2).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);
    ASSERT_TRUE(service.InvalidateSession({"worker-a", "instance-a"}));
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(100));
    EXPECT_FALSE(serviceFixture.Projection().Wait(std::chrono::milliseconds(150)));
    EXPECT_FALSE(serviceFixture.Projection().IsConverged());
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "ROLLBACK", nullptr, nullptr, nullptr));
    ASSERT_TRUE(serviceFixture.Projection().Wait(std::chrono::seconds(3)));
    EXPECT_TRUE(serviceFixture.Projection().IsConverged());
    sqlite3_stmt* query = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_prepare_v2(external, "SELECT COUNT(*) FROM plugin_runtime", -1, &query, nullptr));
    ASSERT_EQ(SQLITE_ROW, sqlite3_step(query));
    EXPECT_EQ(sqlite3_column_int(query, 0), 0);
    sqlite3_finalize(query);
    sqlite3_close(external);
    EXPECT_EQ(service.NodeCount(), 0U);
}

TEST_F(NodeServiceTest, ProjectionRetriesLatestFullSnapshotWithoutAnotherReport)
{
    sqlite3* external = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &external));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr));
    test::ProjectedNodeService serviceFixture({}, *m_runtimeDb);
    auto& service = serviceFixture.Nodes();
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 2).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 7)).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 8)).accepted);
    EXPECT_FALSE(serviceFixture.Projection().Wait(std::chrono::milliseconds(150)));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "ROLLBACK", nullptr, nullptr, nullptr));
    ASSERT_TRUE(serviceFixture.Projection().Wait(std::chrono::seconds(3)));
    sqlite3_stmt* query = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_prepare_v2(external, "SELECT plugin_id FROM plugin_runtime", -1, &query, nullptr));
    ASSERT_EQ(SQLITE_ROW, sqlite3_step(query));
    EXPECT_STREQ(reinterpret_cast<const char*>(sqlite3_column_text(query, 0)), "test.model.8");
    sqlite3_finalize(query);
    sqlite3_close(external);
}

TEST(NodeNotificationsTest, ConnectsBeforeStartRejectsRunningReplacementAndDisconnectsAfterStop)
{
    std::size_t changed = 0;
    std::vector<NodeSessionIdentity> removed;
    NodeService service;
    service.ConfigureNotifications(
        [&](const NodeSessionIdentity& session) { removed.push_back(session); },
        [&] {
            ++changed;
            // 通知必须在目录锁外，允许接收者读取权威快照。
            static_cast<void>(service.CaptureSnapshot());
        }
    );
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 2).accepted);
    EXPECT_EQ(changed, 1U);
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-b", 2).accepted);
    ASSERT_EQ(removed.size(), 1U);
    EXPECT_EQ(removed.front(), (NodeSessionIdentity{"worker-a", "instance-a"}));
    EXPECT_EQ(changed, 2U);
    ASSERT_TRUE(service.Start());
    EXPECT_THROW(service.ConfigureNotifications({}, {}), std::logic_error);
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-c", 2).accepted);
    EXPECT_EQ(changed, 3U);
    ASSERT_EQ(removed.size(), 2U);
    EXPECT_EQ(removed.back(), (NodeSessionIdentity{"worker-a", "instance-b"}));
    service.Stop();
    service.ConfigureNotifications({}, {});
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-d", 2).accepted);
    EXPECT_EQ(changed, 3U);
    EXPECT_EQ(removed.size(), 2U);
}

TEST_F(NodeServiceTest, CapacityNotificationsRunOutsideDirectoryLockAndCanBeDisconnected)
{
    NodeService service;
    std::atomic<int> notifications{0};
    service.SetCapacityChanged([&] {
        EXPECT_EQ(service.NodeCount(), 1U);
        ++notifications;
    });
    ASSERT_TRUE(service.RegisterNode("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);
    const auto before = notifications.load();
    auto reservation = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(reservation));
    EXPECT_EQ(notifications.load(), before);
    EXPECT_EQ(std::get<ReserveFailure>(service.ReserveNode(Route("model/7"), 1)), ReserveFailure::kCapacity);
    reservation = ReserveFailure::kUnavailable;
    EXPECT_EQ(notifications.load(), before + 1);
    auto next = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(next));
    service.SetCapacityChanged({});
    next = ReserveFailure::kUnavailable;
    EXPECT_EQ(notifications.load(), before + 1);
}

TEST_F(NodeServiceTest, OldReservationReleaseNotifiesWithoutFreeingNewInstanceSlot)
{
    NodeService service;
    ASSERT_TRUE(service.RegisterNode("worker-a", "old", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "old")).accepted);
    auto old = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(old));
    ASSERT_TRUE(service.RegisterNode("worker-a", "new", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "new")).accepted);
    auto current = service.ReserveNode(Route("model/7"), 1);
    ASSERT_TRUE(std::holds_alternative<NodeReservation>(current));
    std::atomic<int> notifications{0};
    service.SetCapacityChanged([&] { ++notifications; });
    old = ReserveFailure::kUnavailable;
    EXPECT_EQ(notifications.load(), 1);
    EXPECT_EQ(std::get<ReserveFailure>(service.ReserveNode(Route("model/7"), 1)), ReserveFailure::kCapacity);
    current = ReserveFailure::kUnavailable;
    EXPECT_EQ(notifications.load(), 2);
    service.SetCapacityChanged({});
}

}  // namespace
}  // namespace dcp

/**
 * @file WorkerServiceTest.cpp
 * @brief Master Worker 状态权威测试
 */

#include <atomic>
#include <chrono>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <sqlite3.h>
#include <unistd.h>

#include "../../support/ExecutionFixture.h"
#include "../../support/PluginAdvertisementTestSupport.h"
#include "runtime/node/WorkerService.h"
#include "runtime/projection/RuntimeDb.h"

namespace dcp {
namespace {

PluginSelection Route(std::string_view value)
{
    return test::TestSelection("test.model." + std::string(value.substr(value.find_last_of('/') + 1)));
}

WorkerPluginReport MakeReport(
    const std::string& endpoint, const std::string& instanceId, std::int64_t pluginId = 7,
    const std::string& name = "测试模型"
)
{
    static std::atomic<std::uint64_t> sequence{0};
    WorkerPluginReport report;
    report.reportSequence = ++sequence;
    report.session = {endpoint, instanceId};
    auto descriptor = test::TestDescriptor("test.model." + std::to_string(pluginId));
    descriptor.displayName = name;
    report.instances.push_back(test::AdvertisePlugin(std::move(descriptor), instanceId));
    return report;
}

class WorkerServiceTest : public ::testing::Test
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

TEST_F(WorkerServiceTest, ReservationSurvivesOwnerAndMoveAssignment)
{
    std::optional<WorkerReservation> reservation;
    {
        WorkerService service({}, *m_runtimeDb);
        ASSERT_TRUE(service.RegisterWorker("localhost:9000", "old", 2).accepted);
        ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("localhost:9000", "old")).accepted);
        auto first = service.ReserveWorker(Route("model/7"), 1, 1);
        auto second = service.ReserveWorker(Route("model/7"), 1, 1);
        reservation.emplace(std::get<WorkerReservation>(std::move(first)));
        *reservation = std::get<WorkerReservation>(std::move(second));
        EXPECT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker(Route("model/7"), 1, 1)));
    }
    EXPECT_EQ("old", reservation->Target().workerInstanceId);
    reservation.reset();
}

TEST_F(WorkerServiceTest, ProjectionWriteFailureDoesNotChangeBusinessRouting)
{
    sqlite3* external = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &external));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "DROP TABLE worker_runtime", nullptr, nullptr, nullptr));
    ASSERT_EQ(SQLITE_OK, sqlite3_close(external));
    WorkerService service({}, *m_runtimeDb);
    EXPECT_TRUE(service.RegisterWorker("worker-a", "instance-a", 2).accepted);
    // Schema 故障将由后台对账修复；注册应答不等待 SQLite。
    EXPECT_TRUE(service.WaitProjection(std::chrono::seconds(2)));
    EXPECT_TRUE(m_runtimeDb->IsAvailable());
    EXPECT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);
    EXPECT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker(Route("model/7"), 1, 1)));
}

TEST_F(WorkerServiceTest, RegistrationReplacesEndpointOwner)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 2).accepted);
    const auto replacement = service.RegisterWorker("worker-a", "instance-b", 3);

    ASSERT_TRUE(replacement.accepted);
    if (!replacement.replacedSession) {
        FAIL() << "替换注册丢失旧会话信息";
        return;
    }
    EXPECT_EQ("instance-a", replacement.replacedSession->instanceId);
    EXPECT_FALSE(service.TouchWorker({"worker-a", "instance-a"}));
    EXPECT_TRUE(service.TouchWorker({"worker-a", "instance-b"}));
}

TEST_F(WorkerServiceTest, PluginReportDrivesReservationAndCapacity)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);

    auto first = service.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(first));
    EXPECT_EQ("worker-a", std::get<WorkerReservation>(first).Target().endpoint);
    const auto full = service.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(full));
    EXPECT_EQ(ReserveFailure::kUnavailable, std::get<ReserveFailure>(full));
    first = ReserveFailure::kUnavailable;
    EXPECT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker(Route("model/7"), 1, 1)));
}

TEST_F(WorkerServiceTest, ConcurrentReservationsNeverExceedCapacity)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 4).accepted);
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
            auto result = service.ReserveWorker(Route("model/7"), 1, 1);
            attempted.fetch_add(1, std::memory_order_release);
            if (std::holds_alternative<WorkerReservation>(result)) {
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
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker(Route("model/7"), 1, 1)));
}

TEST_F(WorkerServiceTest, OldReservationReleasesOnlyItsOwnSlot)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-old", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-old")).accepted);
    auto oldReservation = service.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(oldReservation));

    // 同一 endpoint 由新实例替换后，旧实例 slot 不再参与调度。
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-new", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-new")).accepted);
    ASSERT_TRUE(service.RegisterWorker("worker-b", "instance-b", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-b", "instance-b")).accepted);

    auto first = service.ReserveWorker(Route("model/7"), 1, 1);
    auto second = service.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(first));
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(second));

    // 释放旧 reservation 不得误减新实例 slot：两个新 slot 均满载，再次预留应失败。
    oldReservation = ReserveFailure::kUnavailable;
    const auto overflow = service.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(overflow));
    EXPECT_EQ(ReserveFailure::kUnavailable, std::get<ReserveFailure>(overflow));
}

TEST_F(WorkerServiceTest, ReservationDistinguishesMissingRoute)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);

    const auto missing = service.ReserveWorker(Route("model/99"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(missing));
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(missing));
}

TEST_F(WorkerServiceTest, PluginReportReplacementAndClearUpdateRouteIndex)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 7)).accepted);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker(Route("model/7"), 1, 1)));

    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 8)).accepted);
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(service.ReserveWorker(Route("model/7"), 1, 1)));
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker(Route("model/8"), 1, 1)));

    auto emptyReport = MakeReport("worker-a", "instance-a");
    emptyReport.instances.clear();
    ASSERT_TRUE(service.ApplyReleaseReport(emptyReport).accepted);
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(service.ReserveWorker(Route("model/8"), 1, 1)));
}

TEST_F(WorkerServiceTest, EqualLoadUsesEndpointRoundRobinAndCapacityUsesNormalizedLoad)
{
    WorkerService equalService({}, *m_runtimeDb);
    for (const auto& endpoint : {"worker-a", "worker-b"}) {
        ASSERT_TRUE(equalService.RegisterWorker(endpoint, endpoint, 2).accepted);
        ASSERT_TRUE(equalService.ApplyReleaseReport(MakeReport(endpoint, endpoint)).accepted);
    }
    std::string firstEndpoint;
    {
        auto first = equalService.ReserveWorker(Route("model/7"), 1, 1);
        ASSERT_TRUE(std::holds_alternative<WorkerReservation>(first));
        firstEndpoint = std::get<WorkerReservation>(first).Target().endpoint;
    }
    auto second = equalService.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(second));
    EXPECT_EQ("worker-a", firstEndpoint);
    EXPECT_EQ("worker-b", std::get<WorkerReservation>(second).Target().endpoint);

    WorkerService normalizedService({}, *m_runtimeDb);
    ASSERT_TRUE(normalizedService.RegisterWorker("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(normalizedService.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);
    ASSERT_TRUE(normalizedService.RegisterWorker("worker-b", "instance-b", 2).accepted);
    ASSERT_TRUE(normalizedService.ApplyReleaseReport(MakeReport("worker-b", "instance-b")).accepted);
    auto first = normalizedService.ReserveWorker(Route("model/7"), 1, 1);
    auto secondNormalized = normalizedService.ReserveWorker(Route("model/7"), 1, 1);
    auto third = normalizedService.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(first));
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(secondNormalized));
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(third));
    EXPECT_EQ("worker-a", std::get<WorkerReservation>(first).Target().endpoint);
    EXPECT_EQ("worker-b", std::get<WorkerReservation>(secondNormalized).Target().endpoint);
    EXPECT_EQ("worker-b", std::get<WorkerReservation>(third).Target().endpoint);
}

TEST_F(WorkerServiceTest, UnsweptExpiredWorkerIsIgnoredByRouteIndex)
{
    auto now = std::chrono::steady_clock::now();
    WorkerServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    WorkerService service(options, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);

    now += std::chrono::milliseconds(11);
    const auto result = service.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(result));
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(result));
    EXPECT_EQ(1U, service.ExpireSessions());
}

TEST_F(WorkerServiceTest, StalePluginReportCannotOverwriteNewInstance)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-new", 1).accepted);

    const auto stale = service.ApplyReleaseReport(MakeReport("worker-a", "instance-old"));
    EXPECT_FALSE(stale.accepted);
    EXPECT_TRUE(service.ListPluginDescriptors().empty());
}

TEST_F(WorkerServiceTest, ReleaseDiscoveryAndContractConflictUseCompleteIdentity)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 2).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 7, "模型A")).accepted);
    ASSERT_TRUE(service.RegisterWorker("worker-b", "instance-b", 2).accepted);
    EXPECT_TRUE(service.ApplyReleaseReport(MakeReport("worker-b", "instance-b", 7, "模型B")).accepted);
    auto conflicting = MakeReport("worker-b", "instance-b", 7);
    conflicting.instances.front().advertisement.definition.packageDigest.assign(64, 'b');
    EXPECT_FALSE(service.ApplyReleaseReport(conflicting).accepted);
    const auto plugins = service.ListPluginDescriptors();
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("test.model.7", plugins.front().pluginId);
    EXPECT_EQ(std::string(64, 'a'), plugins.front().packageDigest);
}

TEST_F(WorkerServiceTest, ConditionalInvalidationPreservesReplacement)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-new", 1).accepted);

    EXPECT_FALSE(service.InvalidateSession({"worker-a", "instance-old"}));
    EXPECT_TRUE(service.HasWorker("worker-a"));
    EXPECT_TRUE(service.InvalidateSession({"worker-a", "instance-new"}));
    EXPECT_FALSE(service.HasWorker("worker-a"));
}

TEST_F(WorkerServiceTest, ExpiryUsesHeartbeatOfCurrentInstance)
{
    auto now = std::chrono::steady_clock::now();
    WorkerServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    WorkerService service(options, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 1).accepted);

    now += std::chrono::milliseconds(11);
    EXPECT_EQ(1U, service.ExpireSessions());
    EXPECT_FALSE(service.HasWorker("worker-a"));
}

TEST_F(WorkerServiceTest, SelectionReplacementReportsAndExpiryRemainAtomicUnderConcurrency)
{
    std::atomic<std::int64_t> nowMilliseconds{0};
    WorkerServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(5);
    options.clockNow = [&nowMilliseconds]() {
        return WorkerServiceTimePoint{} + std::chrono::milliseconds(nowMilliseconds.load(std::memory_order_acquire));
    };
    WorkerService service(options, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-initial", 2).accepted);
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
            if (!service.RegisterWorker("worker-a", instanceId, 2).accepted) {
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
                auto result = service.ReserveWorker(routeKey, 1, 1);
                if (std::holds_alternative<WorkerReservation>(result) &&
                    std::get<WorkerReservation>(result).Target().endpoint != "worker-a") {
                    invalidSelection.store(true, std::memory_order_release);
                }
                if (std::holds_alternative<WorkerReservation>(result)) {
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
    ASSERT_TRUE(service.RegisterWorker("worker-a", finalInstance, 1).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", finalInstance, 7)).accepted);
    EXPECT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker(Route("model/7"), 1, 1)));

    nowMilliseconds.fetch_add(6, std::memory_order_acq_rel);
    service.ExpireSessions();
    const auto expired = service.ReserveWorker(Route("model/7"), 1, 1);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(expired));
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(expired));
}

TEST_F(WorkerServiceTest, SessionRemovedCallbackCarriesOldInstanceIdentity)
{
    // DCP-05：实例替换、显式失效、心跳过期三条路径均需发出移除事件，
    // 且携带的是**被移除实例**的身份，否则装配层无法按旧身份清客户端缓存
    auto now = std::chrono::steady_clock::now();
    WorkerServiceOptions options;
    options.heartbeatTimeout = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    std::vector<WorkerSession> removedSessions;
    options.sessionRemovedCallback = [&removedSessions](const WorkerSession& session) {
        removedSessions.push_back(session);
    };
    WorkerService service(options, *m_runtimeDb);

    // 路径一：实例替换 —— 通知携带被替换的旧身份，而不是新身份
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 1).accepted);
    EXPECT_TRUE(removedSessions.empty());
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-b", 1).accepted);
    ASSERT_EQ(1U, removedSessions.size());
    EXPECT_EQ("worker-a", removedSessions.back().endpoint);
    EXPECT_EQ("instance-a", removedSessions.back().instanceId);

    // 路径二：显式失效
    EXPECT_TRUE(service.InvalidateSession({"worker-a", "instance-b"}));
    ASSERT_EQ(2U, removedSessions.size());
    EXPECT_EQ("instance-b", removedSessions.back().instanceId);

    // 失配身份不得发出事件（否则迟到事件会误删新实例的缓存）
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-c", 1).accepted);
    EXPECT_FALSE(service.InvalidateSession({"worker-a", "instance-stale"}));
    ASSERT_EQ(2U, removedSessions.size());

    // 路径三：心跳过期（worker-a/instance-c 与 worker-c/instance-x 均在旧时刻注册，同时过期）
    ASSERT_TRUE(service.RegisterWorker("worker-c", "instance-x", 1).accepted);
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
    EXPECT_FALSE(service.HasWorker("worker-a"));
    EXPECT_FALSE(service.HasWorker("worker-c"));
}

TEST_F(WorkerServiceTest, MissingSessionRemovedCallbackIsSafe)
{
    // 未装配回调时三条路径均不得报错，保持向后兼容
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 1).accepted);
    EXPECT_TRUE(service.RegisterWorker("worker-a", "instance-b", 1).accepted);
    EXPECT_TRUE(service.InvalidateSession({"worker-a", "instance-b"}));
    EXPECT_EQ(0U, service.ExpireSessions());
}

TEST_F(WorkerServiceTest, LockedProjectionDoesNotDelayControlAndLatestRemovalEventuallyConverges)
{
    sqlite3* external = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &external));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr));
    WorkerService service({}, *m_runtimeDb);
    const auto started = std::chrono::steady_clock::now();
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 2).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a")).accepted);
    ASSERT_TRUE(service.InvalidateSession({"worker-a", "instance-a"}));
    EXPECT_LT(std::chrono::steady_clock::now() - started, std::chrono::milliseconds(100));
    EXPECT_FALSE(service.WaitProjection(std::chrono::milliseconds(150)));
    EXPECT_FALSE(service.IsProjectionConverged());
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "ROLLBACK", nullptr, nullptr, nullptr));
    ASSERT_TRUE(service.WaitProjection(std::chrono::seconds(3)));
    EXPECT_TRUE(service.IsProjectionConverged());
    sqlite3_stmt* query = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_prepare_v2(external, "SELECT COUNT(*) FROM plugin_runtime", -1, &query, nullptr));
    ASSERT_EQ(SQLITE_ROW, sqlite3_step(query));
    EXPECT_EQ(sqlite3_column_int(query, 0), 0);
    sqlite3_finalize(query);
    sqlite3_close(external);
    EXPECT_EQ(service.WorkerCount(), 0U);
}

TEST_F(WorkerServiceTest, ProjectionRetriesLatestFullSnapshotWithoutAnotherReport)
{
    sqlite3* external = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &external));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr));
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a", 2).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 7)).accepted);
    ASSERT_TRUE(service.ApplyReleaseReport(MakeReport("worker-a", "instance-a", 8)).accepted);
    EXPECT_FALSE(service.WaitProjection(std::chrono::milliseconds(150)));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "ROLLBACK", nullptr, nullptr, nullptr));
    ASSERT_TRUE(service.WaitProjection(std::chrono::seconds(3)));
    sqlite3_stmt* query = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_prepare_v2(external, "SELECT plugin_id FROM plugin_runtime", -1, &query, nullptr));
    ASSERT_EQ(SQLITE_ROW, sqlite3_step(query));
    EXPECT_STREQ(reinterpret_cast<const char*>(sqlite3_column_text(query, 0)), "test.model.8");
    sqlite3_finalize(query);
    sqlite3_close(external);
}

}  // namespace
}  // namespace dcp

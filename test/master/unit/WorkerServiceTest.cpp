/**
 * @file WorkerServiceTest.cpp
 * @brief WorkerService 单元测试
 *
 * 验证 Worker 注册/注销、快照应用、路由选择、会话失效和 TTL 过期。
 */

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>

#include <unistd.h>

#include <gtest/gtest.h>
#include <sqlite3.h>

#include "Job/JobRegistry.h"
#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerService.h"

namespace dcp {
namespace {

std::int64_t QueryInt(const std::filesystem::path& path, const std::string& sql)
{
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db != nullptr) {
            sqlite3_close(db);
        }
        return -1;
    }
    sqlite3_stmt* statement = nullptr;
    std::int64_t value = -1;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        value = sqlite3_column_int64(statement, 0);
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return value;
}

std::string QueryText(const std::filesystem::path& path, const std::string& sql)
{
    sqlite3* db = nullptr;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (db != nullptr) {
            sqlite3_close(db);
        }
        return {};
    }
    sqlite3_stmt* statement = nullptr;
    std::string value;
    if (sqlite3_prepare_v2(db, sql.c_str(), -1, &statement, nullptr) == SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        const auto* raw = sqlite3_column_text(statement, 0);
        if (raw != nullptr) {
            value = reinterpret_cast<const char*>(raw);
        }
    }
    sqlite3_finalize(statement);
    sqlite3_close(db);
    return value;
}

WorkerSnapshot MakeRouteSnapshot(const std::string& endpoint, const std::string& instanceId, std::uint64_t revision,
                                 const std::string& routeKey, std::uint32_t activeTasks = 0, std::uint32_t maxTasks = 4)
{
    WorkerSnapshot snapshot;
    snapshot.endpoint = endpoint;
    snapshot.workerInstanceId = instanceId;
    snapshot.revision = revision;
    snapshot.supportedRouteKeys.push_back(routeKey);
    snapshot.activeTasks = activeTasks;
    snapshot.maxTasks = maxTasks;
    return snapshot;
}

WorkerSnapshot MakePluginSnapshot(const std::string& endpoint, const std::string& instanceId, std::uint64_t revision,
                                  std::int64_t pluginId, std::int64_t processId)
{
    WorkerSnapshot snapshot = MakeRouteSnapshot(endpoint, instanceId, revision, "model/" + std::to_string(pluginId));
    PluginView plugin;
    plugin.instanceId = "plugin-instance-" + std::to_string(pluginId);
    plugin.rpcEndpoint = "127.0.0.1:" + std::to_string(9100 + pluginId);
    plugin.processId = processId;
    plugin.pluginId = pluginId;
    plugin.contractDigest = "digest-" + std::to_string(pluginId);
    plugin.kind = PluginKind::kModel;
    plugin.capabilities = {"test"};
    plugin.modelInfoJson = "{}";
    plugin.routeKey = "model/" + std::to_string(pluginId);
    snapshot.plugins.push_back(std::move(plugin));
    return snapshot;
}

WorkerPluginReport MakeV2PluginReport(const std::string& endpoint, const std::string& instanceId,
                                      std::int64_t pluginId = 7)
{
    WorkerPluginReport report;
    report.session = {endpoint, instanceId};
    report.plugins.push_back({PluginKey{PluginType::kModel, "", pluginId}, "测试模型"});
    return report;
}

class WorkerServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_dbPath = std::filesystem::temp_directory_path() / ("dcp_worker_service_" + std::to_string(getpid()) + ".db");
        std::filesystem::remove(m_dbPath);
        RuntimeDbOptions dbOptions;
        dbOptions.dbPath = m_dbPath;
        m_runtimeDb = std::make_unique<RuntimeDb>(dbOptions);
        ASSERT_TRUE(m_runtimeDb->Initialize(getpid()));
    }

    void TearDown() override
    {
        m_runtimeDb->Close();
        m_runtimeDb.reset();
        std::filesystem::remove(m_dbPath);
    }

    WorkerServiceOptions m_options;
    JobRegistry m_registry;
    std::filesystem::path m_dbPath;
    std::unique_ptr<RuntimeDb> m_runtimeDb;
};

TEST_F(WorkerServiceTest, RegisterWorkerReportsIdempotenceAndReplacedSession)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);

    const WorkerRegisterResult first = service.RegisterWorker("worker-a", "instance-a");
    EXPECT_TRUE(first.accepted);
    EXPECT_FALSE(first.replacedSession.has_value());

    const WorkerRegisterResult duplicate = service.RegisterWorker("worker-a", "instance-a");
    EXPECT_TRUE(duplicate.accepted);
    EXPECT_FALSE(duplicate.replacedSession.has_value());

    const WorkerRegisterResult replacement = service.RegisterWorker("worker-a", "instance-b");
    ASSERT_TRUE(replacement.accepted);
    ASSERT_TRUE(replacement.replacedSession.has_value());
    EXPECT_EQ("worker-a", replacement.replacedSession->endpoint);
    EXPECT_EQ("instance-a", replacement.replacedSession->instanceId);
}

TEST_F(WorkerServiceTest, SnapshotRejectsUnregisteredWorker)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    const auto result = service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));
    EXPECT_EQ(SnapshotApplyStatus::kUnregistered, result.status);
}

TEST_F(WorkerServiceTest, SnapshotAppliesAndSelects)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    const auto applyResult = service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));
    ASSERT_TRUE(applyResult.IsAccepted());

    const auto selection = service.SelectWorker("model/7");
    ASSERT_EQ(WorkerRouteSelectionStatus::kReady, selection.status);
    ASSERT_TRUE(selection.target.has_value());
    EXPECT_EQ("worker-a", selection.target->endpoint);
    EXPECT_EQ("instance-a", selection.target->workerInstanceId);
}

TEST_F(WorkerServiceTest, SelectWorkerReturnsNotFoundForMissingRoute)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    const auto selection = service.SelectWorker("model/missing");
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, selection.status);
    EXPECT_FALSE(selection.target.has_value());
}

TEST_F(WorkerServiceTest, SelectWorkerReturnsUnavailableWhenAllFull)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7", 4, 4));

    const auto selection = service.SelectWorker("model/7");
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, selection.status);
    EXPECT_FALSE(selection.target.has_value());
}

TEST_F(WorkerServiceTest, StaleSnapshotRejected)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 5, "model/7"));

    const auto staleResult = service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 3, "model/7"));
    EXPECT_EQ(SnapshotApplyStatus::kStale, staleResult.status);
    EXPECT_EQ(5U, service.GetAcceptedSnapshotRevision("worker-a"));
}

TEST_F(WorkerServiceTest, InvalidateSessionRemovesWorkerAndFailsJobs)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));

    // 创建一个绑定到 worker-a 的 Job
    JobRecord record;
    record.jobId = "job-1";
    record.routeKey = "model/7";
    record.workerEndpoint = "worker-a";
    record.workerInstanceId = "instance-a";
    record.updatedAt = std::chrono::steady_clock::now();
    ASSERT_TRUE(m_registry.CreatePendingJob(record));

    const bool removed = service.InvalidateSession({"worker-a", "instance-a"}, "Worker 实例已变更");
    EXPECT_TRUE(removed);
    EXPECT_FALSE(service.HasWorker("worker-a"));

    const auto job = m_registry.FindJob("job-1");
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(JobState::kFailed, job->state);
    EXPECT_EQ("Worker 实例已变更", job->errorMessage);
}

TEST_F(WorkerServiceTest, InvalidateSessionRejectsMismatchedInstance)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-b");

    const bool removed = service.InvalidateSession({"worker-a", "instance-a"}, "不应成功");
    EXPECT_FALSE(removed);
    EXPECT_TRUE(service.HasWorker("worker-a"));
}

TEST_F(WorkerServiceTest, UnregisterWorkerRemovesAndFailsJobs)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));

    JobRecord record;
    record.jobId = "job-1";
    record.routeKey = "model/7";
    record.workerEndpoint = "worker-a";
    record.workerInstanceId = "instance-a";
    record.updatedAt = std::chrono::steady_clock::now();
    ASSERT_TRUE(m_registry.CreatePendingJob(record));

    EXPECT_TRUE(service.UnregisterWorker("worker-a", "instance-a"));
    EXPECT_FALSE(service.HasWorker("worker-a"));
    EXPECT_EQ(JobState::kFailed, m_registry.FindJob("job-1")->state);
}

TEST_F(WorkerServiceTest, ExpireSessionsRemovesStaleWorkers)
{
    auto now = std::chrono::steady_clock::time_point{};
    m_options.snapshotTtl = std::chrono::seconds(10);
    m_options.firstSnapshotGracePeriod = std::chrono::seconds(10);
    m_options.clockNow = [&now]() { return now; };
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));

    JobRecord record;
    record.jobId = "job-1";
    record.routeKey = "model/7";
    record.workerEndpoint = "worker-a";
    record.workerInstanceId = "instance-a";
    record.updatedAt = std::chrono::steady_clock::now();
    ASSERT_TRUE(m_registry.CreatePendingJob(record));

    // 未过期时不移除
    now += std::chrono::seconds(5);
    EXPECT_EQ(0U, service.ExpireSessions());
    EXPECT_TRUE(service.HasWorker("worker-a"));

    // 过期后移除并收敛 Job
    now += std::chrono::seconds(6);
    EXPECT_EQ(1U, service.ExpireSessions());
    EXPECT_FALSE(service.HasWorker("worker-a"));
    EXPECT_EQ(JobState::kFailed, m_registry.FindJob("job-1")->state);
    EXPECT_EQ("绑定 Worker 快照已过期", m_registry.FindJob("job-1")->errorMessage);
}

TEST_F(WorkerServiceTest, RegisterReplacementFailsOldSessionJobs)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));

    JobRecord record;
    record.jobId = "job-1";
    record.routeKey = "model/7";
    record.workerEndpoint = "worker-a";
    record.workerInstanceId = "instance-a";
    record.updatedAt = std::chrono::steady_clock::now();
    ASSERT_TRUE(m_registry.CreatePendingJob(record));

    // 新实例替换旧实例
    const auto result = service.RegisterWorker("worker-a", "instance-b");
    ASSERT_TRUE(result.accepted);
    ASSERT_TRUE(result.replacedSession.has_value());

    // 旧实例的 Job 被收敛
    const auto job = m_registry.FindJob("job-1");
    ASSERT_TRUE(job.has_value());
    EXPECT_EQ(JobState::kFailed, job->state);
    EXPECT_EQ("Worker 实例已替换", job->errorMessage);
}

TEST_F(WorkerServiceTest, ConditionalRegistrationDoesNotReplace)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-b");

    const auto result = service.RegisterWorker("worker-a", "instance-a", WorkerRegisterMode::kOnlyIfAbsent);
    EXPECT_FALSE(result.accepted);
    EXPECT_EQ(WorkerRegisterStatus::kEndpointOccupied, result.status);
    EXPECT_TRUE(service.HasWorker("worker-a"));
}

TEST_F(WorkerServiceTest, IsWorkerAvailableChecksFreshness)
{
    auto now = std::chrono::steady_clock::time_point{};
    m_options.snapshotTtl = std::chrono::seconds(10);
    m_options.firstSnapshotGracePeriod = std::chrono::seconds(10);
    m_options.clockNow = [&now]() { return now; };
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");

    // 无快照时不可用
    EXPECT_FALSE(service.IsWorkerAvailable("worker-a", "instance-a"));

    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));
    EXPECT_TRUE(service.IsWorkerAvailable("worker-a", "instance-a"));

    // 过期后不可用
    now += std::chrono::seconds(11);
    EXPECT_FALSE(service.IsWorkerAvailable("worker-a", "instance-a"));
}

TEST_F(WorkerServiceTest, RoundRobinDistributesAcrossEqualLoadWorkers)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    service.RegisterWorker("worker-b", "instance-b");
    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));
    service.ApplySnapshot(MakeRouteSnapshot("worker-b", "instance-b", 1, "model/7"));

    std::unordered_set<std::string> selectedEndpoints;
    for (int i = 0; i < 4; ++i) {
        const auto selection = service.SelectWorker("model/7");
        ASSERT_TRUE(selection.target.has_value());
        selectedEndpoints.insert(selection.target->endpoint);
    }
    EXPECT_EQ(2U, selectedEndpoints.size());
}

TEST_F(WorkerServiceTest, ExcludedEndpointsAreSkipped)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    service.RegisterWorker("worker-a", "instance-a");
    service.RegisterWorker("worker-b", "instance-b");
    service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));
    service.ApplySnapshot(MakeRouteSnapshot("worker-b", "instance-b", 1, "model/7"));

    const auto selection = service.SelectWorker("model/7", {"worker-a"});
    ASSERT_TRUE(selection.target.has_value());
    EXPECT_EQ("worker-b", selection.target->endpoint);
}

TEST_F(WorkerServiceTest, ProductionFlowProjectsRegisterSnapshotAndOffline)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);

    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a").accepted);
    EXPECT_EQ("OFFLINE", QueryText(m_dbPath, "SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));

    const auto snapshot = MakePluginSnapshot("worker-a", "instance-a", 1, 7, 4321);
    ASSERT_EQ(SnapshotApplyStatus::kApplied, service.ApplySnapshot(snapshot).status);
    EXPECT_EQ("ONLINE", QueryText(m_dbPath, "SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ(4321, QueryInt(m_dbPath, "SELECT process_id FROM plugin_runtime WHERE plugin_id=7"));
    EXPECT_EQ("RUNNING", QueryText(m_dbPath, "SELECT status FROM plugin_runtime WHERE plugin_id=7"));

    ASSERT_TRUE(service.UnregisterWorker("worker-a", "instance-a"));
    EXPECT_EQ("OFFLINE", QueryText(m_dbPath, "SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ("UNKNOWN", QueryText(m_dbPath, "SELECT status FROM plugin_runtime WHERE plugin_id=7"));
}

TEST_F(WorkerServiceTest, ReplacementAndExpiryProjectOffline)
{
    auto now = std::chrono::steady_clock::time_point{};
    m_options.snapshotTtl = std::chrono::milliseconds(10);
    m_options.firstSnapshotGracePeriod = std::chrono::milliseconds(10);
    m_options.clockNow = [&now]() { return now; };
    WorkerService service(m_options, m_registry, *m_runtimeDb);

    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-a").accepted);
    ASSERT_TRUE(service.ApplySnapshot(MakePluginSnapshot("worker-a", "instance-a", 1, 7, 4321)).IsAccepted());
    ASSERT_TRUE(service.RegisterWorker("worker-a", "instance-b").accepted);
    EXPECT_EQ("OFFLINE", QueryText(m_dbPath, "SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ("UNKNOWN", QueryText(m_dbPath, "SELECT status FROM plugin_runtime WHERE plugin_id=7"));

    ASSERT_TRUE(service.ApplySnapshot(MakePluginSnapshot("worker-a", "instance-b", 1, 8, 8765)).IsAccepted());
    now += std::chrono::milliseconds(11);
    ASSERT_EQ(1U, service.ExpireSessions());
    EXPECT_EQ("OFFLINE", QueryText(m_dbPath, "SELECT status FROM worker_runtime WHERE worker_endpoint='worker-a'"));
    EXPECT_EQ("UNKNOWN", QueryText(m_dbPath, "SELECT status FROM plugin_runtime WHERE plugin_id=8"));
}

TEST_F(WorkerServiceTest, V2HeartbeatRefreshesExactInstanceTtl)
{
    auto now = std::chrono::steady_clock::time_point{};
    m_options.snapshotTtl = std::chrono::milliseconds(10);
    m_options.clockNow = [&now]() { return now; };
    WorkerService service(m_options, m_registry, *m_runtimeDb);

    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 4).accepted);
    now += std::chrono::milliseconds(9);
    EXPECT_FALSE(service.TouchWorker({"worker-a", "stale-instance"}));
    EXPECT_TRUE(service.TouchWorker({"worker-a", "instance-a"}));
    now += std::chrono::milliseconds(9);
    EXPECT_EQ(0U, service.ExpireSessions());
    now += std::chrono::milliseconds(2);
    EXPECT_EQ(1U, service.ExpireSessions());
}

TEST_F(WorkerServiceTest, ReserveWorkerDistinguishesMissingRouteAndExhaustedCapacity)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, service.ReserveWorker("model/7").status);

    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeV2PluginReport("worker-a", "instance-a")).accepted);
    WorkerReservationResult first = service.ReserveWorker("model/7");
    ASSERT_EQ(WorkerRouteSelectionStatus::kReady, first.status);
    ASSERT_TRUE(first.reservation.has_value());
    EXPECT_EQ("worker-a", first.reservation->Target().endpoint);
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, service.ReserveWorker("model/7").status);

    first.reservation.reset();
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, service.ReserveWorker("model/7").status);
}

TEST_F(WorkerServiceTest, ConcurrentReservationsNeverExceedRegisteredCapacity)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 3).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeV2PluginReport("worker-a", "instance-a")).accepted);

    std::atomic<bool> start{false};
    std::mutex reservationsMutex;
    std::vector<WorkerReservation> reservations;
    std::vector<std::thread> callers;
    for (int i = 0; i < 24; ++i) {
        callers.emplace_back([&]() {
            while (!start.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            WorkerReservationResult result = service.ReserveWorker("model/7");
            if (result.reservation.has_value()) {
                std::lock_guard<std::mutex> lock(reservationsMutex);
                reservations.push_back(std::move(*result.reservation));
            }
        });
    }
    start.store(true, std::memory_order_release);
    for (auto& caller : callers) {
        caller.join();
    }

    EXPECT_EQ(3U, reservations.size());
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, service.ReserveWorker("model/7").status);
    reservations.clear();
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, service.ReserveWorker("model/7").status);
}

TEST_F(WorkerServiceTest, OldReservationReleaseDoesNotChangeReplacementCapacity)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-old", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeV2PluginReport("worker-a", "instance-old")).accepted);
    WorkerReservationResult oldReservation = service.ReserveWorker("model/7");
    ASSERT_TRUE(oldReservation.reservation.has_value());

    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-new", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeV2PluginReport("worker-a", "instance-new")).accepted);
    WorkerReservationResult newReservation = service.ReserveWorker("model/7");
    ASSERT_TRUE(newReservation.reservation.has_value());

    oldReservation.reservation.reset();
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, service.ReserveWorker("model/7").status);
    newReservation.reservation.reset();
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, service.ReserveWorker("model/7").status);
}

TEST_F(WorkerServiceTest, ReservationMoveAssignmentReleasesPreviousSlotExactlyOnce)
{
    WorkerService service(m_options, m_registry, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeV2PluginReport("worker-a", "instance-a", 7)).accepted);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-b", "instance-b", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeV2PluginReport("worker-b", "instance-b", 8)).accepted);

    WorkerReservationResult modelSeven = service.ReserveWorker("model/7");
    WorkerReservationResult modelEight = service.ReserveWorker("model/8");
    ASSERT_TRUE(modelSeven.reservation.has_value());
    ASSERT_TRUE(modelEight.reservation.has_value());

    *modelSeven.reservation = std::move(*modelEight.reservation);
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, service.ReserveWorker("model/7").status);
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, service.ReserveWorker("model/8").status);

    modelSeven.reservation.reset();
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, service.ReserveWorker("model/8").status);
}

TEST_F(WorkerServiceTest, ProjectionFailureDoesNotRollbackRegistrationOrRouting)
{
    sqlite3* blocker = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &blocker));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(blocker, "BEGIN EXCLUSIVE", nullptr, nullptr, nullptr));

    WorkerService service(m_options, m_registry, *m_runtimeDb);
    const auto registered = service.RegisterWorker("worker-a", "instance-a");
    EXPECT_TRUE(registered.accepted);
    EXPECT_TRUE(service.HasWorker("worker-a"));
    EXPECT_FALSE(m_runtimeDb->IsAvailable());

    sqlite3_exec(blocker, "ROLLBACK", nullptr, nullptr, nullptr);
    sqlite3_close(blocker);

    const auto applied = service.ApplySnapshot(MakeRouteSnapshot("worker-a", "instance-a", 1, "model/7"));
    EXPECT_EQ(SnapshotApplyStatus::kApplied, applied.status);
    const auto selected = service.SelectWorker("model/7");
    ASSERT_TRUE(selected.target.has_value());
    EXPECT_EQ("worker-a", selected.target->endpoint);
}

}  // namespace
}  // namespace dcp

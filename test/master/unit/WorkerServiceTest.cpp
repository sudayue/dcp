/**
 * @file WorkerServiceTest.cpp
 * @brief WorkerService 单元测试
 *
 * 验证 Worker 注册/注销、快照应用、路由选择、会话失效和 TTL 过期。
 */

#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_set>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Job/JobRegistry.h"
#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerService.h"

namespace dcp {
namespace {

WorkerPluginSnapshot MakeRouteSnapshot(const std::string& endpoint, const std::string& instanceId,
                                       std::uint64_t revision, const std::string& routeKey,
                                       std::uint32_t activeTasks = 0, std::uint32_t maxTasks = 4)
{
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = endpoint;
    snapshot.workerInstanceId = instanceId;
    snapshot.revision = revision;
    snapshot.supportedRouteKeys.push_back(routeKey);
    snapshot.activeTasks = activeTasks;
    snapshot.maxTasks = maxTasks;
    return snapshot;
}

class WorkerServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        RuntimeDbOptions dbOptions;
        dbOptions.dbPath = "/tmp/dcp_test_worker_service.db";
        m_runtimeDb = std::make_unique<RuntimeDb>(dbOptions);
        m_runtimeDb->Initialize(getpid());
    }

    void TearDown() override
    {
        m_runtimeDb->Close();
        m_runtimeDb.reset();
    }

    WorkerServiceOptions m_options;
    JobRegistry m_registry;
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

}  // namespace
}  // namespace dcp

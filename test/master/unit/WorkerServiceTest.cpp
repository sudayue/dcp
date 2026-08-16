/**
 * @file WorkerServiceTest.cpp
 * @brief Master v2 Worker 状态权威测试
 */

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerService.h"

namespace dcp {
namespace {

WorkerPluginReport MakeReport(const std::string& endpoint, const std::string& instanceId, std::int64_t pluginId = 7,
                              const std::string& name = "测试模型")
{
    WorkerPluginReport report;
    report.session = {endpoint, instanceId};
    report.plugins.push_back({PluginKey{PluginType::kModel, "", pluginId}, name});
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
        ASSERT_TRUE(m_runtimeDb->Initialize(getpid()));
    }

    void TearDown() override
    {
        m_runtimeDb.reset();
        std::filesystem::remove(m_dbPath);
    }

    std::filesystem::path m_dbPath;
    std::unique_ptr<RuntimeDb> m_runtimeDb;
};

TEST_F(WorkerServiceTest, V2RegistrationReplacesEndpointOwner)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 2).accepted);
    const auto replacement = service.RegisterWorkerV2("worker-a", "instance-b", 3);

    ASSERT_TRUE(replacement.accepted);
    ASSERT_TRUE(replacement.replacedSession.has_value());
    EXPECT_EQ("instance-a", replacement.replacedSession->instanceId);
    EXPECT_FALSE(service.TouchWorker({"worker-a", "instance-a"}));
    EXPECT_TRUE(service.TouchWorker({"worker-a", "instance-b"}));
}

TEST_F(WorkerServiceTest, PluginReportDrivesReservationAndCapacity)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-a")).accepted);

    auto first = service.ReserveWorker("model/7");
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, first.status);
    ASSERT_TRUE(first.reservation.has_value());
    const auto full = service.ReserveWorker("model/7");
    EXPECT_EQ(WorkerRouteSelectionStatus::kUnavailable, full.status);
    first.reservation.reset();
    EXPECT_EQ(WorkerRouteSelectionStatus::kReady, service.ReserveWorker("model/7").status);
}

TEST_F(WorkerServiceTest, ReservationDistinguishesMissingRoute)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-a")).accepted);

    EXPECT_EQ(WorkerRouteSelectionStatus::kNotFound, service.ReserveWorker("model/99").status);
}

TEST_F(WorkerServiceTest, StalePluginReportCannotOverwriteNewInstance)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-new", 1).accepted);

    const auto stale = service.ApplyPluginReport(MakeReport("worker-a", "instance-old"));
    EXPECT_FALSE(stale.accepted);
    EXPECT_TRUE(service.ListPlugins().empty());
}

TEST_F(WorkerServiceTest, LegacySnapshotRequiresCurrentV2Session)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    WorkerSnapshot snapshot;
    snapshot.endpoint = "worker-a";
    snapshot.workerInstanceId = "instance-a";
    snapshot.revision = 1;
    snapshot.plugins.push_back({"plugin-instance", "127.0.0.1:9200", 42, 7, "digest", PluginKind::kModel, "model/7"});

    EXPECT_TRUE(service.ApplySnapshot(snapshot).IsAccepted());
    EXPECT_EQ("model/7", service.ResolveModel(7).routeKey);
    snapshot.workerInstanceId = "instance-old";
    EXPECT_EQ(SnapshotApplyStatus::kInstanceMismatch, service.ApplySnapshot(snapshot).status);
}

TEST_F(WorkerServiceTest, ApplyPluginReport_NameConflictAcrossWorkersRejected)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-b", "instance-b", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-a", 7, "模型A")).accepted);

    const auto conflicting = service.ApplyPluginReport(MakeReport("worker-b", "instance-b", 7, "模型B"));
    EXPECT_FALSE(conflicting.accepted);
    EXPECT_FALSE(conflicting.message.empty());

    const auto plugins = service.ListPlugins();
    ASSERT_EQ(1U, plugins.size());
    EXPECT_EQ("模型A", plugins.front().name);
}

TEST_F(WorkerServiceTest, ConditionalInvalidationPreservesReplacement)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-new", 1).accepted);

    EXPECT_FALSE(service.InvalidateSession({"worker-a", "instance-old"}, "旧调用失败"));
    EXPECT_TRUE(service.HasWorker("worker-a"));
    EXPECT_TRUE(service.InvalidateSession({"worker-a", "instance-new"}, "当前调用失败"));
    EXPECT_FALSE(service.HasWorker("worker-a"));
}

TEST_F(WorkerServiceTest, ExpiryUsesHeartbeatOfCurrentInstance)
{
    auto now = std::chrono::steady_clock::now();
    WorkerServiceOptions options;
    options.snapshotTtl = std::chrono::milliseconds(10);
    options.clockNow = [&now]() { return now; };
    WorkerService service(options, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);

    now += std::chrono::milliseconds(11);
    EXPECT_EQ(1U, service.ExpireSessions());
    EXPECT_FALSE(service.HasWorker("worker-a"));
}

}  // namespace
}  // namespace dcp

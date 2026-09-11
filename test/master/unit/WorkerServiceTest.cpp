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
#include <sqlite3.h>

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

TEST_F(WorkerServiceTest, ProjectionWriteFailureDoesNotChangeBusinessRouting)
{
    sqlite3* external = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.c_str(), &external));
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(external, "DROP TABLE worker_runtime", nullptr, nullptr, nullptr));
    ASSERT_EQ(SQLITE_OK, sqlite3_close(external));
    WorkerService service({}, *m_runtimeDb);
    EXPECT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 2).accepted);
    EXPECT_FALSE(m_runtimeDb->IsAvailable());
    EXPECT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-a")).accepted);
    EXPECT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker("model/7")));
}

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
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(first));
    EXPECT_EQ("worker-a", std::get<WorkerReservation>(first).Target().endpoint);
    const auto full = service.ReserveWorker("model/7");
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(full));
    EXPECT_EQ(ReserveFailure::kUnavailable, std::get<ReserveFailure>(full));
    first = ReserveFailure::kUnavailable;
    EXPECT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker("model/7")));
}

TEST_F(WorkerServiceTest, ConcurrentReservationsNeverExceedCapacity)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 4).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-a")).accepted);

    std::vector<WorkerReservation> held;
    held.reserve(4);
    for (int i = 0; i < 4; ++i) {
        auto result = service.ReserveWorker("model/7");
        ASSERT_TRUE(std::holds_alternative<WorkerReservation>(result));
        held.push_back(std::move(std::get<WorkerReservation>(result)));
    }
    const auto overflow = service.ReserveWorker("model/7");
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(overflow));
    EXPECT_EQ(ReserveFailure::kUnavailable, std::get<ReserveFailure>(overflow));

    held.clear();
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(service.ReserveWorker("model/7")));
}

TEST_F(WorkerServiceTest, OldReservationReleasesOnlyItsOwnSlot)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-old", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-old")).accepted);
    auto oldReservation = service.ReserveWorker("model/7");
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(oldReservation));

    // 同一 endpoint 由新实例替换后，旧实例 slot 不再参与调度。
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-new", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-new")).accepted);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-b", "instance-b", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-b", "instance-b")).accepted);

    auto first = service.ReserveWorker("model/7");
    auto second = service.ReserveWorker("model/7");
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(first));
    ASSERT_TRUE(std::holds_alternative<WorkerReservation>(second));

    // 释放旧 reservation 不得误减新实例 slot：两个新 slot 均满载，再次预留应失败。
    oldReservation = ReserveFailure::kUnavailable;
    const auto overflow = service.ReserveWorker("model/7");
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(overflow));
    EXPECT_EQ(ReserveFailure::kUnavailable, std::get<ReserveFailure>(overflow));
}

TEST_F(WorkerServiceTest, ReservationDistinguishesMissingRoute)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-a")).accepted);

    const auto missing = service.ReserveWorker("model/99");
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(missing));
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(missing));
}

TEST_F(WorkerServiceTest, StalePluginReportCannotOverwriteNewInstance)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-new", 1).accepted);

    const auto stale = service.ApplyPluginReport(MakeReport("worker-a", "instance-old"));
    EXPECT_FALSE(stale.accepted);
    EXPECT_TRUE(service.ListPlugins().empty());
}

TEST_F(WorkerServiceTest, ResolveModelUsesV2ReportedPlugins)
{
    WorkerService service({}, *m_runtimeDb);
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);
    ASSERT_TRUE(service.ApplyPluginReport(MakeReport("worker-a", "instance-a", 7, "测试模型")).accepted);

    EXPECT_EQ("model/7", service.ResolveModel(7).routeKey);
    EXPECT_EQ(ModelLookupStatus::kNotFound, service.ResolveModel(99).status);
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
    ASSERT_TRUE(service.RegisterWorkerV2("worker-a", "instance-a", 1).accepted);

    now += std::chrono::milliseconds(11);
    EXPECT_EQ(1U, service.ExpireSessions());
    EXPECT_FALSE(service.HasWorker("worker-a"));
}

}  // namespace
}  // namespace dcp

/** @brief 无运行时依赖的 Worker 目录边界测试 */
#include <chrono>

#include <gtest/gtest.h>

#include "Worker/WorkerDirectory.h"

namespace dcp {
namespace {
TEST(WorkerDirectoryTest, BalancesNormalizedLoadAndRotatesTies)
{
    const auto now = WorkerServiceTimePoint{};
    WorkerDirectory directory(std::chrono::milliseconds(10));
    const auto route = *execution_contract::RouteKey::Parse("model/7");
    for (const auto& endpoint : {"worker-a", "worker-b"}) {
        ASSERT_TRUE(directory.RegisterWorkerV2(endpoint, endpoint, 2, now).result.accepted);
        ASSERT_TRUE(directory.ApplyPluginReport({{endpoint, endpoint}, {{{PluginType::kModel, "", 7}, "模型"}}}, now)
                        .result.accepted);
    }
    auto first = std::get<WorkerLease>(directory.ReserveWorker(route, now));
    EXPECT_EQ("worker-a", first.Target().endpoint);
    directory.Release(first.slot);
    auto rotated = std::get<WorkerLease>(directory.ReserveWorker(route, now));
    EXPECT_EQ("worker-b", rotated.Target().endpoint);
    auto balanced = std::get<WorkerLease>(directory.ReserveWorker(route, now));
    EXPECT_EQ("worker-a", balanced.Target().endpoint);
    directory.Release(rotated.slot);
    directory.Release(balanced.slot);
}

TEST(WorkerDirectoryTest, CapacityReplacementAndExactTtl)
{
    const auto now = WorkerServiceTimePoint{};
    WorkerDirectory directory(std::chrono::milliseconds(10));
    const auto route = *execution_contract::RouteKey::Parse("model/7");
    WorkerPluginReport report{{"localhost:9000", "old"}, {{{PluginType::kModel, "", 7}, "模型"}}};
    ASSERT_TRUE(directory.RegisterWorkerV2(report.session.endpoint, "old", 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyPluginReport(report, now).result.accepted);
    auto oldLease = std::get<WorkerLease>(directory.ReserveWorker(route, now));
    EXPECT_EQ(ReserveFailure::kUnavailable, std::get<ReserveFailure>(directory.ReserveWorker(route, now)));
    ASSERT_TRUE(directory.RegisterWorkerV2(report.session.endpoint, "new", 1, now).result.accepted);
    report.session.instanceId = "new";
    ASSERT_TRUE(directory.ApplyPluginReport(report, now).result.accepted);
    auto newLease = std::get<WorkerLease>(directory.ReserveWorker(route, now));
    directory.Release(oldLease.slot);
    EXPECT_EQ(ReserveFailure::kUnavailable, std::get<ReserveFailure>(directory.ReserveWorker(route, now)));
    directory.Release(newLease.slot);
    EXPECT_TRUE(directory.ExpireSessions(now + std::chrono::milliseconds(10)).empty());
    EXPECT_EQ(1U, directory.ExpireSessions(now + std::chrono::milliseconds(11)).size());
    EXPECT_EQ(ReserveFailure::kNotFound, std::get<ReserveFailure>(directory.ReserveWorker(route, now)));
}

TEST(WorkerDirectoryTest, ConflictingReportDoesNotReplaceRoutes)
{
    const auto now = WorkerServiceTimePoint{};
    WorkerDirectory directory(std::chrono::milliseconds(10));
    ASSERT_TRUE(directory.RegisterWorkerV2("localhost:9000", "one", 1, now).result.accepted);
    ASSERT_TRUE(directory.RegisterWorkerV2("localhost:9001", "two", 1, now).result.accepted);
    WorkerPluginReport report{{"localhost:9000", "one"}, {{{PluginType::kModel, "", 7}, "模型"}}};
    ASSERT_TRUE(directory.ApplyPluginReport(report, now).result.accepted);
    report.session = {"localhost:9001", "two"};
    report.plugins.front().name = "冲突名称";
    EXPECT_FALSE(directory.ApplyPluginReport(report, now).result.accepted);
    EXPECT_EQ(1U, directory.ListPlugins(now).size());
}
}  // namespace
}  // namespace dcp

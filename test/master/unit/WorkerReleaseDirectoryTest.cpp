/** @file WorkerReleaseDirectoryTest.cpp
 * @brief 精确发布和独立容量 profile 的 Master 核心调度验证。
 */
#include <atomic>
#include <chrono>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "Worker/WorkerDirectory.h"

namespace dcp {
namespace {
PluginDescriptor Descriptor()
{
    PluginDescriptor descriptor;
    descriptor.pluginId = "test.echo";
    descriptor.displayName = "测试能力";
    descriptor.version = "1.0";
    descriptor.packageDigest.assign(64, 'a');
    descriptor.operations = {{"echo.copy", {"echo.input", 1}, {"echo.output", 1}}};
    descriptor.limits.maxInputBytes = 1024;
    descriptor.limits.maxResultBytes = 4096;
    return descriptor;
}

WorkerPluginReport Report(const WorkerSession& session, const std::vector<PluginDescriptor>& descriptors)
{
    static std::atomic<std::uint64_t> sequence{0};
    WorkerPluginReport report;
    report.reportSequence = ++sequence;
    report.session = session;
    report.descriptors = descriptors;
    return report;
}

PluginSelection Selection(const PluginDescriptor& descriptor)
{
    return {descriptor.pluginId, descriptor.version, descriptor.packageDigest, "echo.copy", {"echo.input", 1}};
}

TEST(WorkerReleaseDirectory, SelectionDoesNotCombineByteMaximaFromDifferentInstanceProfiles)
{
    WorkerDirectory directory(std::chrono::seconds(10));
    const WorkerServiceTimePoint now{};
    const WorkerSession session{"127.0.0.1:1", "worker-1"};
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, session.instanceId, 2, now).result.accepted);
    auto first = Descriptor();
    first.limits.maxInputBytes = 16;
    auto second = Descriptor();
    second.limits.maxResultBytes = 16;
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {first, second}), now).result.accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveWorker(Selection(first), 512, 512, now)), ReserveFailure::kNotFound
    );
    auto result = directory.ReserveWorker(Selection(first), 16, 4096, now);
    ASSERT_TRUE(std::holds_alternative<WorkerLease>(result));
    if (const auto* lease = std::get_if<WorkerLease>(&result)) {
        EXPECT_EQ(lease->Target().descriptor.limits, first.limits);
        directory.Release(lease->slot);
    }
    result = directory.ReserveWorker(Selection(second), 1024, 16, now);
    ASSERT_TRUE(std::holds_alternative<WorkerLease>(result));
    if (const auto* lease = std::get_if<WorkerLease>(&result)) {
        EXPECT_EQ(lease->Target().descriptor.limits, second.limits);
        directory.Release(lease->slot);
    }
}

TEST(WorkerReleaseDirectory, DefinitionConflictRejectsWholeReportAndPreservesExistingRoutes)
{
    WorkerDirectory directory(std::chrono::seconds(10));
    const WorkerServiceTimePoint now{};
    const WorkerSession first{"127.0.0.1:1", "worker-1"};
    const WorkerSession second{"127.0.0.1:2", "worker-2"};
    ASSERT_TRUE(directory.RegisterWorker(first.endpoint, first.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.RegisterWorker(second.endpoint, second.instanceId, 2, now).result.accepted);
    auto descriptor = Descriptor();
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(first, {descriptor}), now).result.accepted);
    auto changed = descriptor;
    changed.packageDigest.assign(64, 'b');
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(second, {changed}), now).result.accepted);
    changed = descriptor;
    changed.operations.front().output.version = 2;
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(first, {descriptor, changed}), now).result.accepted);
    auto result = directory.ReserveWorker(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<WorkerLease>(result));
    if (const auto* lease = std::get_if<WorkerLease>(&result)) {
        EXPECT_EQ(lease->Target().endpoint, first.endpoint);
        directory.Release(lease->slot);
    }
}

TEST(WorkerReleaseDirectory, DifferentVersionsAndCapacityProfilesRemainVisibleWhileDisplayNamesDoNotConflict)
{
    WorkerDirectory directory(std::chrono::seconds(10));
    const WorkerServiceTimePoint now{};
    const WorkerSession first{"127.0.0.1:1", "worker-1"};
    const WorkerSession second{"127.0.0.1:2", "worker-2"};
    ASSERT_TRUE(directory.RegisterWorker(first.endpoint, first.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.RegisterWorker(second.endpoint, second.instanceId, 2, now).result.accepted);
    auto original = Descriptor();
    original.displayName = "Zulu";
    auto renamed = original;
    renamed.displayName = "Alpha";
    auto anotherVersion = original;
    anotherVersion.version = "2.0";
    anotherVersion.packageDigest.assign(64, 'b');
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(first, {original, anotherVersion}), now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(second, {renamed}), now).result.accepted);
    const auto available = directory.ListPluginDescriptors(now);
    ASSERT_EQ(available.size(), 2U);
    EXPECT_EQ(available.front().displayName, "Alpha");
    auto result = directory.ReserveWorker(Selection(anotherVersion), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<WorkerLease>(result));
    if (const auto* lease = std::get_if<WorkerLease>(&result)) {
        EXPECT_EQ(lease->Target().endpoint, first.endpoint);
        EXPECT_EQ(lease->Target().descriptor.version, "2.0");
        directory.Release(lease->slot);
    }
}

TEST(WorkerReleaseDirectory, EmptyReportRemovesRoutesAndStaleWorkerCannotReplaceNewSnapshot)
{
    WorkerDirectory directory(std::chrono::seconds(10));
    const WorkerServiceTimePoint now{};
    const WorkerSession session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, session.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {}), now).result.accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveWorker(Selection(descriptor), 1, 1, now)), ReserveFailure::kNotFound
    );
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, "worker-2", 2, now).result.accepted);
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).result.accepted);
    EXPECT_TRUE(directory.ListPluginDescriptors(now).empty());
}

TEST(WorkerReleaseDirectory, ReservationsRespectCapacityAndReleaseTargetsOriginalWorkerAfterReplacement)
{
    WorkerDirectory directory(std::chrono::seconds(10));
    const WorkerServiceTimePoint now{};
    const WorkerSession session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).result.accepted);
    auto result = directory.ReserveWorker(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<WorkerLease>(result));
    const auto* oldLease = std::get_if<WorkerLease>(&result);
    if (!oldLease) {
        return;
    }
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveWorker(Selection(descriptor), 1, 1, now)),
        ReserveFailure::kUnavailable
    );
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, "worker-2", 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report({session.endpoint, "worker-2"}, {descriptor}), now).result.accepted
    );
    auto current = directory.ReserveWorker(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<WorkerLease>(current));
    directory.Release(oldLease->slot);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveWorker(Selection(descriptor), 1, 1, now)),
        ReserveFailure::kUnavailable
    );
    EXPECT_EQ(oldLease->Target().workerInstanceId, "worker-1");
    if (const auto* lease = std::get_if<WorkerLease>(&current)) {
        directory.Release(lease->slot);
    }
}

TEST(WorkerReleaseDirectory, ExpiredWorkerDescriptorsAndRoutesAreUnavailableBeforeSweep)
{
    WorkerDirectory directory(std::chrono::milliseconds(10));
    const WorkerServiceTimePoint now{};
    const WorkerSession session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).result.accepted);
    const auto expired = now + std::chrono::milliseconds(11);
    EXPECT_TRUE(directory.ListPluginDescriptors(expired).empty());
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveWorker(Selection(descriptor), 1, 1, expired)),
        ReserveFailure::kNotFound
    );
    EXPECT_EQ(directory.ExpireSessions(expired).size(), 1U);
}

TEST(WorkerReleaseDirectory, OlderSourceReportCannotRestoreRemovedRoutesOnSameInstance)
{
    WorkerDirectory directory(std::chrono::seconds(10));
    const WorkerServiceTimePoint now{};
    const WorkerSession session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, session.instanceId, 2, now).result.accepted);
    auto oldReport = Report(session, {descriptor});
    oldReport.reportSequence = 10;
    ASSERT_TRUE(directory.ApplyReleaseReport(oldReport, now).result.accepted);
    auto removed = Report(session, {});
    removed.reportSequence = 11;
    ASSERT_TRUE(directory.ApplyReleaseReport(removed, now).result.accepted);
    EXPECT_FALSE(directory.ApplyReleaseReport(oldReport, now).result.accepted);
    EXPECT_FALSE(directory.ApplyReleaseReport(removed, now).result.accepted);
    oldReport.reportSequence = 0;
    EXPECT_FALSE(directory.ApplyReleaseReport(oldReport, now).result.accepted);
    EXPECT_TRUE(directory.ListPluginDescriptors(now).empty());
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, "worker-2", 2, now).result.accepted);
    oldReport.session.instanceId = "worker-2";
    oldReport.reportSequence = 1;
    EXPECT_TRUE(directory.ApplyReleaseReport(oldReport, now).result.accepted);
}

TEST(WorkerReleaseDirectory, NarrowAdmissionPreservesSeparateCapacityAndExpiredSessionRules)
{
    WorkerDirectory directory(std::chrono::milliseconds(10));
    const WorkerServiceTimePoint now{};
    const WorkerSession session{"127.0.0.1:1", "worker-1"};
    auto first = Descriptor();
    first.limits.maxInputBytes = 16;
    auto second = Descriptor();
    second.limits.maxResultBytes = 16;
    ASSERT_TRUE(directory.RegisterWorker(session.endpoint, session.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {first, second}), now).result.accepted);
    const auto invalid = directory.CheckAdmission(Selection(first), 512, 512, now);
    EXPECT_TRUE(invalid.knownRelease);
    EXPECT_FALSE(invalid.outputSchema);
    const auto valid = directory.CheckAdmission(Selection(first), 16, 4096, now);
    ASSERT_TRUE(valid.outputSchema);
    if (valid.outputSchema) {
        EXPECT_EQ(valid.outputSchema->id, "echo.output");
    }
    EXPECT_FALSE(directory.CheckAdmission(Selection(first), 1, 1, now + std::chrono::milliseconds(11)).knownRelease);
}

}  // namespace
}  // namespace dcp

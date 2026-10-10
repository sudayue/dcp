/** @file NodeDirectoryTest.cpp
 * @brief 精确发布和独立容量 profile 的 Master 核心调度验证。
 */
#include <atomic>
#include <chrono>
#include <functional>
#include <string>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "node/NodeDirectory.h"
#include "support/PluginAdvertisementTestSupport.h"

namespace dcp {
namespace {
PluginDefinition Descriptor()
{
    PluginDefinition descriptor;
    descriptor.release.pluginId = "test.echo";
    descriptor.displayName = "测试能力";
    descriptor.release.version = "1.0";
    descriptor.release.packageDigest.assign(64, 'a');
    descriptor.operations = {{"echo.copy", {"echo.input", 1}, {"echo.output", 1}}};
    descriptor.limits.maxInputBytes = 1024;
    descriptor.limits.maxResultBytes = 4096;
    return descriptor;
}

NodePluginReport Report(const NodeSessionIdentity& session, const std::vector<PluginDefinition>& descriptors)
{
    static std::atomic<std::uint64_t> sequence{0};
    NodePluginReport report;
    report.reportSequence = ++sequence;
    report.session = session;
    for (std::size_t index = 0; index < descriptors.size(); ++index) {
        report.instances.push_back(test::AdvertisePlugin(descriptors[index], session.instanceId, index));
    }
    return report;
}

PluginSelection Selection(const PluginDefinition& descriptor)
{
    return {
        {descriptor.release.pluginId, descriptor.release.version, descriptor.release.packageDigest},
        "echo.copy",
        {"echo.input", 1}
    };
}

TEST(WorkerReleaseDirectory, SelectionDoesNotCombineByteMaximaFromDifferentInstanceProfiles)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
    auto first = Descriptor();
    first.limits.maxInputBytes = 16;
    auto second = Descriptor();
    second.limits.maxResultBytes = 16;
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {first, second}), now).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(first), 512, 512, now)), ReserveFailure::kNotFound
    );
    auto result = directory.ReserveNode(Selection(first), 16, 4096, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(result));
    if (const auto* lease = std::get_if<NodeLease>(&result)) {
        EXPECT_EQ(lease->Target().descriptor.limits, first.limits);
        directory.Release(*lease);
    }
    result = directory.ReserveNode(Selection(second), 1024, 16, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(result));
    if (const auto* lease = std::get_if<NodeLease>(&result)) {
        EXPECT_EQ(lease->Target().descriptor.limits, second.limits);
        directory.Release(*lease);
    }
}

TEST(WorkerReleaseDirectory, WithdrawalAndSameUuidReappearanceKeepTheOutstandingSlot)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    auto report = Report(node, {Descriptor()});
    report.instances.front().advertisement.capabilities.maxLiveSessions = 1;
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    auto held = directory.ReserveNode(Selection(Descriptor()), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(node, {}), now).accepted);
    report.reportSequence += 10;
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, 1, now)),
        ReserveFailure::kUnavailable
    );
    directory.Release(std::get<NodeLease>(held));
    EXPECT_TRUE(std::holds_alternative<NodeLease>(directory.ReserveNode(Selection(Descriptor()), 1, 1, now)));
}

TEST(WorkerReleaseDirectory, SameInstanceReportRequiresFrozenMetadataAndKeepsHeldCapacity)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    auto report = Report(node, {Descriptor()});
    report.instances.front().advertisement.capabilities.maxLiveSessions = 1;
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    auto held = directory.ReserveNode(Selection(Descriptor()), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
    ++report.reportSequence;
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, 1, now)),
        ReserveFailure::kUnavailable
    );
    const std::vector<std::function<void(PluginInstanceAdvertisement&)>> changes{
        [](auto& instance) { instance.instanceName = "另一个展示名"; },
        [](auto& instance) { instance.rpcEndpoint = "127.0.0.1:20001"; },
        [](auto& instance) { instance.advertisement.capabilities.enabledOperations.front().maxInputBytes = 512; },
    };
    for (const auto& change : changes) {
        auto changed = report;
        ++changed.reportSequence;
        change(changed.instances.front());
        EXPECT_FALSE(directory.ApplyReleaseReport(changed, now).accepted);
    }
    directory.Release(std::get<NodeLease>(held));
    auto fresh = directory.ReserveNode(Selection(Descriptor()), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(fresh));
    EXPECT_EQ(std::get<NodeLease>(fresh).Target().pluginEndpoint, report.instances.front().rpcEndpoint);
    directory.Release(std::get<NodeLease>(fresh));
}

TEST(WorkerReleaseDirectory, DefinitionConflictRejectsWholeReportAndPreservesExistingRoutes)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity first{"127.0.0.1:1", "worker-1"};
    const NodeSessionIdentity second{"127.0.0.1:2", "worker-2"};
    ASSERT_TRUE(directory.RegisterNode(first.endpoint, first.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(second.endpoint, second.instanceId, 2, now).result.accepted);
    auto descriptor = Descriptor();
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(first, {descriptor}), now).accepted);
    auto changed = descriptor;
    changed.release.packageDigest.assign(64, 'b');
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(second, {changed}), now).accepted);
    changed = descriptor;
    changed.operations.front().output.version = 2;
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(first, {descriptor, changed}), now).accepted);
    auto result = directory.ReserveNode(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(result));
    if (const auto* lease = std::get_if<NodeLease>(&result)) {
        EXPECT_EQ(lease->Target().endpoint, first.endpoint);
        directory.Release(*lease);
    }
}

TEST(WorkerReleaseDirectory, DifferentVersionsAndCapacityProfilesRemainVisibleWhileDisplayNamesDoNotConflict)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity first{"127.0.0.1:1", "worker-1"};
    const NodeSessionIdentity second{"127.0.0.1:2", "worker-2"};
    ASSERT_TRUE(directory.RegisterNode(first.endpoint, first.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(second.endpoint, second.instanceId, 2, now).result.accepted);
    auto original = Descriptor();
    original.displayName = "Zulu";
    auto renamed = original;
    renamed.displayName = "Alpha";
    auto anotherVersion = original;
    anotherVersion.release.version = "2.0";
    anotherVersion.release.packageDigest.assign(64, 'b');
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(first, {original, anotherVersion}), now).accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(second, {renamed}), now).accepted);
    const auto available = directory.ListPluginPublications(now);
    ASSERT_EQ(available.size(), 2U);
    EXPECT_EQ(available.front().displayName, "Alpha");
    auto result = directory.ReserveNode(Selection(anotherVersion), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(result));
    if (const auto* lease = std::get_if<NodeLease>(&result)) {
        EXPECT_EQ(lease->Target().endpoint, first.endpoint);
        EXPECT_EQ(lease->Target().descriptor.release.version, "2.0");
        directory.Release(*lease);
    }
}

TEST(WorkerReleaseDirectory, EmptyReportRemovesRoutesAndStaleWorkerCannotReplaceNewSnapshot)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {}), now).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, 1, now)), ReserveFailure::kNotFound
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, "worker-2", 2, now).result.accepted);
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).accepted);
    EXPECT_TRUE(directory.ListPluginPublications(now).empty());
}

TEST(WorkerReleaseDirectory, ReservationsRespectCapacityAndReleaseTargetsOriginalWorkerAfterReplacement)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).accepted);
    auto result = directory.ReserveNode(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(result));
    const auto* oldLease = std::get_if<NodeLease>(&result);
    if (!oldLease) {
        return;
    }
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, 1, now)), ReserveFailure::kUnavailable
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, "worker-2", 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report({session.endpoint, "worker-2"}, {descriptor}), now).accepted);
    auto current = directory.ReserveNode(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(current));
    directory.Release(*oldLease);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, 1, now)), ReserveFailure::kUnavailable
    );
    EXPECT_EQ(oldLease->Target().nodeInstanceId, "worker-1");
    if (const auto* lease = std::get_if<NodeLease>(&current)) {
        directory.Release(*lease);
    }
}

TEST(WorkerReleaseDirectory, ExpiredWorkerDescriptorsAndRoutesAreUnavailableBeforeSweep)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).accepted);
    const auto expired = now + std::chrono::milliseconds(11);
    EXPECT_TRUE(directory.ListPluginPublications(expired).empty());
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, 1, expired)), ReserveFailure::kNotFound
    );
    EXPECT_EQ(directory.ExpireSessions(expired).size(), 1U);
}

TEST(WorkerReleaseDirectory, OlderSourceReportCannotRestoreRemovedRoutesOnSameInstance)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
    auto oldReport = Report(session, {descriptor});
    oldReport.reportSequence = 10;
    ASSERT_TRUE(directory.ApplyReleaseReport(oldReport, now).accepted);
    auto removed = Report(session, {});
    removed.reportSequence = 11;
    ASSERT_TRUE(directory.ApplyReleaseReport(removed, now).accepted);
    EXPECT_FALSE(directory.ApplyReleaseReport(oldReport, now).accepted);
    EXPECT_FALSE(directory.ApplyReleaseReport(removed, now).accepted);
    oldReport.reportSequence = 0;
    EXPECT_FALSE(directory.ApplyReleaseReport(oldReport, now).accepted);
    EXPECT_TRUE(directory.ListPluginPublications(now).empty());
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, "worker-2", 2, now).result.accepted);
    oldReport.session.instanceId = "worker-2";
    oldReport.reportSequence = 1;
    EXPECT_TRUE(directory.ApplyReleaseReport(oldReport, now).accepted);
}

TEST(WorkerReleaseDirectory, NarrowAdmissionPreservesSeparateCapacityAndExpiredSessionRules)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto first = Descriptor();
    first.limits.maxInputBytes = 16;
    auto second = Descriptor();
    second.limits.maxResultBytes = 16;
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {first, second}), now).accepted);
    const auto invalid = directory.CheckAdmission(Selection(first), 512, 512, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(invalid));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(invalid), NodeAdmissionFailure::kBudgetUnsupported);
    const auto valid = directory.CheckAdmission(Selection(first), 16, 4096, now);
    ASSERT_TRUE(std::holds_alternative<PluginOperation>(valid));
    EXPECT_EQ(std::get<PluginOperation>(valid), first.operations.front());
    const auto expired = directory.CheckAdmission(Selection(first), 1, 1, now + std::chrono::milliseconds(11));
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(expired));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(expired), NodeAdmissionFailure::kContractNotFound);
}

TEST(WorkerReleaseDirectory, AdmissionDistinguishesMissingContractFromDisabledOperation)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto descriptor = Descriptor();
    descriptor.operations.push_back({"echo.other", {"echo.other.input", 1}, {"echo.other.output", 1}});
    auto report = Report(session, {descriptor});
    report.instances.front().advertisement.capabilities.enabledOperations.erase(
        report.instances.front().advertisement.capabilities.enabledOperations.begin()
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    const auto disabled = directory.CheckAdmission(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(disabled));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(disabled), NodeAdmissionFailure::kOperationDisabled);

    auto selection = Selection(descriptor);
    selection.input.version = 2;
    const auto wrongSchema = directory.CheckAdmission(selection, 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(wrongSchema));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(wrongSchema), NodeAdmissionFailure::kContractNotFound);
    selection = Selection(descriptor);
    selection.operation = "echo.missing";
    const auto missingOperation = directory.CheckAdmission(selection, 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(missingOperation));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(missingOperation), NodeAdmissionFailure::kContractNotFound);
}

TEST(WorkerReleaseDirectory, AdmissionReturnsContractWithoutReservingOrRequiringFreeSlots)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).accepted);
    EXPECT_TRUE(std::holds_alternative<PluginOperation>(directory.CheckAdmission(Selection(descriptor), 1, 1, now)));
    const auto reserved = directory.ReserveNode(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
    EXPECT_TRUE(std::holds_alternative<PluginOperation>(directory.CheckAdmission(Selection(descriptor), 1, 1, now)));
    const auto exhausted = directory.ReserveNode(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(exhausted));
    EXPECT_EQ(std::get<ReserveFailure>(exhausted), ReserveFailure::kUnavailable);
    directory.Release(std::get<NodeLease>(reserved));
}

TEST(WorkerReleaseDirectory, DataProducerResolutionUsesCurrentNodeAndVerifiedInstanceReport)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    const auto report = Report(node, {Descriptor()});
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    const auto& producer = report.instances.front();
    EXPECT_EQ(directory.ResolveDataProducer(node.instanceId, producer.instanceId, now), producer.rpcEndpoint);
    EXPECT_EQ(directory.ResolveDataProducer(node.instanceId, node.instanceId, now), node.endpoint);
    EXPECT_FALSE(directory.ResolveDataProducer("node-old", producer.instanceId, now));
    EXPECT_FALSE(directory.ResolveDataProducer(node.instanceId, "producer-old", now));
    EXPECT_FALSE(
        directory.ResolveDataProducer(node.instanceId, producer.instanceId, now + std::chrono::milliseconds(11))
    );
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, "node-2", 2, now).result.accepted);
    EXPECT_FALSE(directory.ResolveDataProducer(node.instanceId, producer.instanceId, now));
}

}  // namespace
}  // namespace dcp

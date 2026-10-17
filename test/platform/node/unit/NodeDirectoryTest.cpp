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
    descriptor.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    descriptor.limits.maxInputSize = 1024;
    descriptor.limits.maxResultSize = 4096;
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
    return {{descriptor.release.pluginId, descriptor.release.version}, "echo.copy"};
}

TEST(WorkerReleaseDirectory, SelectionDoesNotCombineByteMaximaFromDifferentInstanceProfiles)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
    auto first = Descriptor();
    first.limits.maxInputSize = 16;
    auto second = Descriptor();
    second.limits.maxResultSize = 16;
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

TEST(WorkerReleaseDirectory, ChildBudgetIsFrozenWithActualReservationAndRootRemainsStrict)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    constexpr std::size_t kMiB = 1024 * 1024;
    auto small = Descriptor();
    small.limits.maxResultSize = 16 * kMiB;
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(node, {small}), now).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(small), 1, 64 * kMiB, now)), ReserveFailure::kNotFound
    );
    auto reserved = directory.ReserveChildNode(Selection(small), 1, 64 * kMiB, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
    const auto lease = std::get<NodeLease>(reserved);
    EXPECT_EQ(lease.maxResultSize, 16 * kMiB);
    const auto instance = lease.Target().pluginInstanceId;
    auto large = small;
    large.limits.maxResultSize = 32 * kMiB;
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(node, {large}), now).accepted);
    EXPECT_EQ(lease.maxResultSize, 16 * kMiB);
    EXPECT_EQ(lease.Target().pluginInstanceId, instance);
    auto next = directory.ReserveChildNode(Selection(large), 1, 64 * kMiB, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(next));
    EXPECT_EQ(std::get<NodeLease>(next).maxResultSize, 32 * kMiB);
    EXPECT_NE(std::get<NodeLease>(next).Target().pluginInstanceId, instance);
    directory.Release(lease);
    directory.Release(std::get<NodeLease>(next));
}

TEST(WorkerReleaseDirectory, ChildUsesOneProfileAndExistingRoundRobinWithoutCapacityPreference)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 4, now).result.accepted);
    auto inputSmall = Descriptor();
    inputSmall.limits.maxInputSize = 16;
    auto outputSmall = Descriptor();
    outputSmall.limits.maxResultSize = 16;
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(node, {inputSmall, outputSmall}), now).accepted);
    auto reserved = directory.ReserveChildNode(Selection(inputSmall), 512, 4096, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
    EXPECT_EQ(std::get<NodeLease>(reserved).maxResultSize, 16U);
    EXPECT_EQ(std::get<NodeLease>(reserved).Target().descriptor.limits, outputSmall.limits);
    directory.Release(std::get<NodeLease>(reserved));
    auto first = directory.ReserveChildNode(Selection(inputSmall), 16, 4096, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(first));
    auto second = directory.ReserveChildNode(Selection(inputSmall), 16, 4096, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(second));
    EXPECT_NE(
        std::get<NodeLease>(first).Target().pluginInstanceId, std::get<NodeLease>(second).Target().pluginInstanceId
    );
    for (const auto* result : {&first, &second}) {
        const auto& lease = std::get<NodeLease>(*result);
        EXPECT_EQ(lease.maxResultSize, lease.Target().descriptor.limits.maxResultSize);
        directory.Release(lease);
    }
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveChildNode(Selection(inputSmall), 1025, 4096, now)),
        ReserveFailure::kNotFound
    );
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveChildNode(Selection(inputSmall), 1, 0, now)),
        ReserveFailure::kNotFound
    );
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
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, 1, now)), ReserveFailure::kCapacity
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
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, 1, now)), ReserveFailure::kCapacity
    );
    const std::vector<std::function<void(PluginInstanceAdvertisement&)>> changes{
        [](auto& instance) { instance.instanceName = "另一个展示名"; },
        [](auto& instance) { instance.rpcEndpoint = "127.0.0.1:20001"; },
        [](auto& instance) { instance.advertisement.capabilities.enabledOperations.front().maxInputSize = 512; },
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
    changed.release.version += "+other";
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(second, {changed}), now).accepted);
    changed = descriptor;
    changed.operations.front().outputEncoding = PayloadEncoding::kProtobuf;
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
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, 1, now)), ReserveFailure::kCapacity
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, "worker-2", 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report({session.endpoint, "worker-2"}, {descriptor}), now).accepted);
    auto current = directory.ReserveNode(Selection(descriptor), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(current));
    directory.Release(*oldLease);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, 1, now)), ReserveFailure::kCapacity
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
    first.limits.maxInputSize = 16;
    auto second = Descriptor();
    second.limits.maxResultSize = 16;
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
    descriptor.operations.push_back({"echo.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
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
    EXPECT_EQ(std::get<ReserveFailure>(exhausted), ReserveFailure::kCapacity);
    directory.Release(std::get<NodeLease>(reserved));
}

TEST(WorkerReleaseDirectory, EquivalentVersionTextConflictPreservesPublishedRoutes)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity first{"127.0.0.1:1", "worker-1"};
    const NodeSessionIdentity second{"127.0.0.1:2", "worker-2"};
    const auto original = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(first.endpoint, first.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(second.endpoint, second.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(first, {original}), now).accepted);
    auto alias = original;
    alias.release.version = "1.0.0";
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(second, {alias}), now).accepted);
    EXPECT_FALSE(directory.ApplyReleaseReport(Report(second, {original, alias}), now).accepted);
    const auto reserved = directory.ReserveNode(Selection(original), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
    directory.Release(std::get<NodeLease>(reserved));
    EXPECT_TRUE(directory.ApplyReleaseReport(Report(second, {original}), now).accepted);
}

TEST(WorkerReleaseDirectory, HighestSemanticVersionDoesNotFallBackForOperationOrCapacity)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    auto lower = Descriptor();
    lower.release.version = "1.9.0";
    auto higher = lower;
    higher.release.version = "1.10.0";
    higher.operations.front().name = "echo.other";
    const NodeSessionIdentity lowerSession{"127.0.0.1:1", "lower-node"};
    const NodeSessionIdentity higherSession{"127.0.0.1:2", "higher-node"};
    ASSERT_TRUE(directory.RegisterNode(lowerSession.endpoint, lowerSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(higherSession.endpoint, higherSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(lowerSession, {lower}), now).accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(higherSession, {higher}), now).accepted);
    const auto frozen = directory.FreezeReleases(now);
    ASSERT_TRUE(frozen);
    ASSERT_EQ(frozen->at(lower.release.pluginId).version, "1.10.0");
    const PluginSelection selection{frozen->at(lower.release.pluginId), "echo.copy"};
    const auto missing = directory.CheckAdmission(selection, 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(missing));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(missing), NodeAdmissionFailure::kContractNotFound);
    const auto prepared = directory.PreparePublicRoot(lower.release.pluginId, PayloadEncoding::kJson, 1, 4096, now);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(prepared));
    EXPECT_EQ(std::get<RootSelection>(prepared).selection.release, higher.release);

    auto newest = lower;
    newest.release.version = "2.0.0";
    newest.limits.maxInputSize = 1;
    const NodeSessionIdentity newestSession{"127.0.0.1:3", "newest-node"};
    ASSERT_TRUE(directory.RegisterNode(newestSession.endpoint, newestSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(newestSession, {newest}), now).accepted);
    const auto current = directory.FreezeReleases(now);
    ASSERT_EQ(current->at(lower.release.pluginId).version, "2.0.0");
    const PluginSelection tooLarge{current->at(lower.release.pluginId), "echo.copy"};
    const auto unsupported = directory.CheckAdmission(tooLarge, 2, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(unsupported));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(unsupported), NodeAdmissionFailure::kBudgetUnsupported);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PreparePublicRoot(lower.release.pluginId, PayloadEncoding::kJson, 2, 4096, now)
        ),
        RootSelectionFailure::kCapacityUnsupported
    );
    EXPECT_EQ(frozen->at(lower.release.pluginId).version, "1.10.0");
}

TEST(WorkerReleaseDirectory, PreparePublicRootReturnsSoleDeclaredOperationAcrossEnabledSubsets)
{
    for (const auto* operationName : {"model.invoke", "single_public"}) {
        NodeDirectory directory(std::chrono::seconds(10));
        const NodeServiceTimePoint now{};
        const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
        auto descriptor = Descriptor();
        descriptor.operations.front().name = operationName;
        descriptor.operations.push_back(
            {"calculate", PayloadEncoding::kJson, PayloadEncoding::kJson, PluginOperationKind::kCompute,
             PluginOperationVisibility::kInternal}
        );
        auto report = Report(session, {descriptor, descriptor});
        report.instances.front().advertisement.capabilities.enabledOperations.erase(
            report.instances.front().advertisement.capabilities.enabledOperations.begin()
        );
        ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
        ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
        const auto prepared =
            directory.PreparePublicRoot(descriptor.release.pluginId, PayloadEncoding::kJson, 1, 4096, now);
        ASSERT_TRUE(std::holds_alternative<RootSelection>(prepared));
        const auto& selected = std::get<RootSelection>(prepared);
        EXPECT_EQ(selected.operation, descriptor.operations.front());
        EXPECT_EQ(selected.releases->at(descriptor.release.pluginId), selected.selection.release);
    }
}

TEST(WorkerReleaseDirectory, PreparePublicRootPrefersCanonicalContractEvenWhenDisabled)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto descriptor = Descriptor();
    descriptor.operations.push_back(
        {"calculate", PayloadEncoding::kBinary, PayloadEncoding::kBinary, PluginOperationKind::kWorkflow,
         PluginOperationVisibility::kPublic}
    );
    auto report = Report(session, {descriptor});
    report.instances.front().advertisement.capabilities.enabledOperations.pop_back();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PreparePublicRoot(descriptor.release.pluginId, PayloadEncoding::kBinary, 1, 4096, now)
        ),
        RootSelectionFailure::kCapacityUnsupported
    );
    const auto admission = directory.CheckAdmission({descriptor.release, "calculate"}, 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(admission));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(admission), NodeAdmissionFailure::kOperationDisabled);
}

TEST(WorkerReleaseDirectory, PreparePublicRootRejectsMultipleNamesDespiteDisjointEnabledSubsets)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto descriptor = Descriptor();
    descriptor.operations.push_back({"echo.other", PayloadEncoding::kJson, PayloadEncoding::kBinary});
    auto report = Report(session, {descriptor, descriptor});
    report.instances.front().advertisement.capabilities.enabledOperations.pop_back();
    report.instances.back().advertisement.capabilities.enabledOperations.erase(
        report.instances.back().advertisement.capabilities.enabledOperations.begin()
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PreparePublicRoot(descriptor.release.pluginId, PayloadEncoding::kJson, 1, 4096, now)
        ),
        RootSelectionFailure::kNoPublicOperation
    );
}

TEST(WorkerReleaseDirectory, PreparePublicRootRejectsInternalOnlyAndUnknownExactReleases)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto internal = Descriptor();
    internal.operations.front().name = "calculate";
    internal.operations.front().visibility = PluginOperationVisibility::kInternal;
    auto publicDefinition = Descriptor();
    publicDefinition.release.pluginId = "test.public";
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {internal, publicDefinition}), now).accepted);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PreparePublicRoot(internal.release.pluginId, PayloadEncoding::kJson, 1, 4096, now)
        ),
        RootSelectionFailure::kNoPublicOperation
    );
    EXPECT_TRUE(std::holds_alternative<RootSelection>(
        directory.PreparePublicRoot(publicDefinition.release.pluginId, PayloadEncoding::kJson, 1, 4096, now)
    ));
    EXPECT_EQ(
        std::get<RootSelectionFailure>(directory.PreparePublicRoot(
            publicDefinition.release.pluginId, PayloadEncoding::kJson, 1, 4096, now + std::chrono::seconds(11)
        )),
        RootSelectionFailure::kReleaseNotFound
    );
    EXPECT_EQ(
        std::get<RootSelectionFailure>(directory.PreparePublicRoot("test.missing", PayloadEncoding::kJson, 1, 4096, now)
        ),
        RootSelectionFailure::kReleaseNotFound
    );
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PreparePublicRoot(publicDefinition.release.pluginId, PayloadEncoding::kBinary, 1, 4096, now)
        ),
        RootSelectionFailure::kEncodingMismatch
    );
}

TEST(WorkerReleaseDirectory, PreparePublicRootDoesNotFallBackFromSelectedOrExpiredRelease)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity lowerSession{"127.0.0.1:1", "lower-node"};
    const NodeSessionIdentity higherSession{"127.0.0.1:2", "higher-node"};
    const auto lower = Descriptor();
    auto higher = lower;
    higher.release.version = "2.0";
    higher.operations.push_back({"echo.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    ASSERT_TRUE(directory.RegisterNode(lowerSession.endpoint, lowerSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(higherSession.endpoint, higherSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(lowerSession, {lower}), now).accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(higherSession, {higher}), now).accepted);
    const auto frozen = directory.FreezeReleases(now);
    ASSERT_EQ(frozen->at(lower.release.pluginId), higher.release);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PreparePublicRoot(lower.release.pluginId, PayloadEncoding::kJson, 1, 4096, now)
        ),
        RootSelectionFailure::kNoPublicOperation
    );
    ASSERT_TRUE(directory.TouchNode(lowerSession, now + std::chrono::milliseconds(6)));
    const auto expired = now + std::chrono::milliseconds(11);
    const auto prepared = directory.PreparePublicRoot(lower.release.pluginId, PayloadEncoding::kJson, 1, 4096, expired);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(prepared));
    EXPECT_EQ(std::get<RootSelection>(prepared).selection.release, lower.release);
    EXPECT_EQ(frozen->at(lower.release.pluginId), higher.release);
    EXPECT_EQ(directory.FreezeReleases(expired)->at(lower.release.pluginId), lower.release);
}

TEST(WorkerReleaseDirectory, FrozenSnapshotSurvivesNewPublicationAndExpiredReleaseFails)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(session, {descriptor}), now).accepted);
    const auto frozen = directory.FreezeReleases(now);
    EXPECT_EQ(directory.FreezeReleases(now), frozen);
    const auto expired = now + std::chrono::milliseconds(11);
    EXPECT_TRUE(directory.FreezeReleases(expired)->empty());
    EXPECT_EQ(frozen->at(descriptor.release.pluginId), descriptor.release);
    const auto unavailable =
        directory.CheckAdmission({frozen->at(descriptor.release.pluginId), "echo.copy"}, 1, 1, expired);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(unavailable));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(unavailable), NodeAdmissionFailure::kContractNotFound);
}

TEST(WorkerReleaseDirectory, UsesActualInstanceRunningCapacityInsteadOfLiveSessions)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"node", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 64, now, 10).result.accepted);
    auto descriptor = Descriptor();
    descriptor.limits.maxRunning = 4;
    auto report = Report(node, {descriptor, descriptor});
    report.instances[0].advertisement.capabilities.maxRunning = 1;
    report.instances[1].advertisement.capabilities.maxRunning = 4;
    ASSERT_TRUE(directory.ApplyReleaseReport(report, now).accepted);
    std::vector<NodeLease> leases;
    std::size_t small = 0;
    std::size_t large = 0;
    for (std::size_t index = 0; index < 5; ++index) {
        auto reserved = directory.ReserveNode(Selection(descriptor), 1, 1, now);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
        leases.push_back(std::get<NodeLease>(reserved));
        if (leases.back().Target().pluginInstanceId == report.instances[0].instanceId) {
            ++small;
        } else {
            ++large;
        }
    }
    EXPECT_EQ(small, 1U);
    EXPECT_EQ(large, 4U);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, 1, now)), ReserveFailure::kUnavailable
    );
    for (const auto& lease : leases) {
        directory.Release(lease);
    }
}

TEST(WorkerReleaseDirectory, BusyPluginDoesNotConsumeAnotherPluginsComputeCapacity)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"node", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 64, now, 4).result.accepted);
    auto first = Descriptor();
    auto second = first;
    second.release.pluginId = "test.other";
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(node, {first, second}), now).accepted);
    auto busy = directory.ReserveNode(Selection(first), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(busy));
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(first), 1, 1, now)), ReserveFailure::kUnavailable
    );
    auto available = directory.ReserveNode(Selection(second), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
    directory.Release(std::get<NodeLease>(busy));
    directory.Release(std::get<NodeLease>(available));
}

TEST(WorkerReleaseDirectory, NodeComputeCapacityIsSeparateFromWorkflowSessions)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"node", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 64, now, 1).result.accepted);
    auto first = Descriptor();
    first.limits.maxRunning = 4;
    first.operations.push_back({"flow", PayloadEncoding::kJson, PayloadEncoding::kJson, PluginOperationKind::kWorkflow}
    );
    auto second = Descriptor();
    second.release.pluginId = "test.other";
    second.limits.maxRunning = 4;
    ASSERT_TRUE(directory.ApplyReleaseReport(Report(node, {first, second}), now).accepted);
    auto compute = directory.ReserveNode(Selection(first), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(compute));
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(second), 1, 1, now)), ReserveFailure::kUnavailable
    );
    auto workflow = directory.ReserveNode({first.release, "flow"}, 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(workflow));
    directory.Release(std::get<NodeLease>(workflow));
    directory.Release(std::get<NodeLease>(compute));
    auto resumed = directory.ReserveNode(Selection(second), 1, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(resumed));
    directory.Release(std::get<NodeLease>(resumed));
}

}  // namespace
}  // namespace dcp

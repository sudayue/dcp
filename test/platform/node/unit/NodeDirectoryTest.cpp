/** @file NodeDirectoryTest.cpp
 * @brief 精确发布和独立容量 profile 的 Master 核心调度验证。
 */
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <memory>
#include <new>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/PluginRegistration.h"
#include "node/NodeDirectory.h"
#include "support/PluginAdvertisementTestSupport.h"

namespace allocation_failure {
thread_local std::ptrdiff_t remaining = -1;

class Scope final
{
public:
    explicit Scope(std::ptrdiff_t count) noexcept { remaining = count; }
    ~Scope() { remaining = -1; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
}  // namespace allocation_failure

// 只在此测试进程的显式 Scope 内注入一次失败；其余分配遵循普通 new/delete 合同。
// 保留真实替换函数调用边界，避免优化器将内部 malloc/free 与调用方的 new/delete 错配。
[[gnu::noinline]] void* operator new(std::size_t size)
{
    if (allocation_failure::remaining == 0) {
        allocation_failure::remaining = -1;
        throw std::bad_alloc();
    }
    if (allocation_failure::remaining > 0) {
        --allocation_failure::remaining;
    }
    if (auto* memory = std::malloc(size == 0 ? 1 : size)) {
        return memory;
    }
    throw std::bad_alloc();
}

[[gnu::noinline]] void* operator new[](std::size_t size)
{
    return ::operator new(size);
}
[[gnu::noinline]] void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}
[[gnu::noinline]] void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    try {
        return ::operator new[](size);
    } catch (...) {
        return nullptr;
    }
}
[[gnu::noinline]] void operator delete(void* memory) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete[](void* memory) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete(void* memory, std::size_t) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete[](void* memory, std::size_t) noexcept
{
    std::free(memory);
}
[[gnu::noinline]] void operator delete(void* memory, const std::nothrow_t&) noexcept
{
    ::operator delete(memory);
}
[[gnu::noinline]] void operator delete[](void* memory, const std::nothrow_t&) noexcept
{
    ::operator delete[](memory);
}

namespace dcp {
namespace {
static_assert(!std::is_copy_constructible_v<NodeLease>);
static_assert(!std::is_copy_assignable_v<NodeLease>);
static_assert(std::is_nothrow_move_constructible_v<NodeLease>);
static_assert(!std::is_move_assignable_v<NodeLease>);
static_assert(!std::is_copy_constructible_v<NodeDirectory>);
static_assert(!std::is_copy_assignable_v<NodeDirectory>);
static_assert(!std::is_move_constructible_v<NodeDirectory>);
static_assert(!std::is_move_assignable_v<NodeDirectory>);

PluginAdvertisement Descriptor()
{
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = "test.echo";
    descriptor.displayName = "测试能力";
    descriptor.contract.release.version = "1.0";
    descriptor.contract.operations = {{"echo.copy", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    descriptor.publishedLimits.maxInputBytes = 1024;
    descriptor.publishedLimits.maxResultBytes = 4096;
    return descriptor;
}

NodePluginReport Report(const NodeSessionIdentity& session, const std::vector<PluginAdvertisement>& descriptors)
{
    static std::atomic<std::uint64_t> sequence{0};
    NodePluginReport report;
    report.reportSequence = ++sequence;
    report.session = session;
    for (std::size_t index = 0; index < descriptors.size(); ++index) {
        report.instances.push_back(test::AdvertisePlugin(descriptors[index], session.instanceId, index));
        report.instances.back().advertisement.maxLiveSessions = descriptors[index].publishedLimits.maxActiveExecutions;
    }
    return report;
}

PluginSelection Selection(const PluginAdvertisement& descriptor)
{
    return {{descriptor.contract.release.pluginId, descriptor.contract.release.version}, "echo.copy"};
}

NodePluginReportResult Apply(NodeDirectory& directory, const NodePluginReport& report, NodeServiceTimePoint now)
{
    return directory.ApplyReleaseReport(
        report.session, report.reportSequence,
        std::make_shared<const std::vector<PluginInstanceAdvertisement>>(report.instances), now
    );
}

TEST(WorkerReleaseDirectory, ReusedSlotsAndReservationsDoNotRetainEarlierCompleteReports)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-a"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 4, now).result.accepted);
    auto report = Report(node, {Descriptor(), Descriptor(), Descriptor()});
    auto original = std::make_shared<const std::vector<PluginInstanceAdvertisement>>(report.instances);
    std::weak_ptr<const std::vector<PluginInstanceAdvertisement>> oldReport = original;
    ASSERT_TRUE(directory.ApplyReleaseReport(report.session, report.reportSequence, original, now).accepted);
    auto held = directory.ReserveNode(Selection(Descriptor()), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
    auto snapshot = directory.CaptureSnapshot();
    original.reset();
    for (std::size_t index = 0; index < report.instances.size(); ++index) {
        ++report.reportSequence;
        report.instances[index].instanceId += "-replacement";
        ASSERT_TRUE(Apply(directory, report, now).accepted);
    }
    EXPECT_FALSE(oldReport.expired());
    EXPECT_NE(snapshot.front().Instances().front().instanceId, report.instances.front().instanceId);
    snapshot.clear();
    EXPECT_TRUE(oldReport.expired());
    EXPECT_FALSE(std::get<NodeLease>(held).Target().pluginInstanceId.empty());
    directory.Release(std::move(std::get<NodeLease>(held)));
}

TEST(WorkerReleaseDirectory, FrozenCacheHonorsHeartbeatBoundaryAndBackwardsSampling)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-a"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 4, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(node, {Descriptor()}), now).accepted);
    const auto first = directory.FreezeReleases(now);
    {
        allocation_failure::Scope failNextAllocation(0);
        EXPECT_EQ(directory.FreezeReleases(now + std::chrono::milliseconds(10)), first);
    }
    ASSERT_TRUE(directory.TouchNode(node, now + std::chrono::milliseconds(5)));
    EXPECT_EQ(directory.FreezeReleases(now + std::chrono::milliseconds(10)), first);
    EXPECT_EQ(directory.FreezeReleases(now + std::chrono::milliseconds(11)), first);
    EXPECT_TRUE(directory.FreezeReleases(now + std::chrono::milliseconds(16))->empty());
    EXPECT_FALSE(directory.FreezeReleases(now + std::chrono::milliseconds(15))->empty());
}

TEST(WorkerReleaseDirectory, BackwardsHeartbeatAndRegistrationDoNotShortenTheCachedLease)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint start{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-a"};
    ASSERT_TRUE(
        directory.RegisterNode(node.endpoint, node.instanceId, 4, start + std::chrono::milliseconds(10)).result.accepted
    );
    ASSERT_TRUE(Apply(directory, Report(node, {Descriptor()}), start + std::chrono::milliseconds(10)).accepted);
    const auto frozen = directory.FreezeReleases(start);
    ASSERT_TRUE(directory.TouchNode(node, start + std::chrono::milliseconds(5)));
    ASSERT_TRUE(
        directory.RegisterNode(node.endpoint, node.instanceId, 4, start + std::chrono::milliseconds(7)).result.accepted
    );
    const auto observedAt = start + std::chrono::milliseconds(19);
    EXPECT_EQ(directory.FreezeReleases(observedAt), frozen);
    EXPECT_TRUE(directory.IsCurrent(node, observedAt));
    EXPECT_TRUE(directory.FreezeReleases(start + std::chrono::milliseconds(21))->empty());
}

TEST(WorkerReleaseDirectory, SelectionUsesInputAndFixedLimitsFromTheSameInstance)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
    auto first = Descriptor();
    first.publishedLimits.maxInputBytes = 16;
    auto second = Descriptor();
    second.publishedLimits.maxResultBytes = 16;
    ASSERT_TRUE(Apply(directory, Report(session, {first, second}), now).accepted);
    auto largeInput = directory.ReserveNode(Selection(first), 512, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(largeInput));
    const auto smallOutputTarget = std::get<NodeLease>(largeInput).Target();
    const auto* smallOutput = &smallOutputTarget.operation;
    ASSERT_NE(smallOutput, nullptr);
    EXPECT_EQ(smallOutput->maxInputBytes, 1024U);
    EXPECT_EQ(smallOutput->maxResultBytes, 16U);
    // 第二实例的计算名额已占用，只能选择输入较小但结果上限较大的第一实例。
    auto smallInput = directory.ReserveNode(Selection(first), 16, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(smallInput));
    const auto largeOutputTarget = std::get<NodeLease>(smallInput).Target();
    const auto* largeOutput = &largeOutputTarget.operation;
    ASSERT_NE(largeOutput, nullptr);
    EXPECT_EQ(largeOutput->maxInputBytes, 16U);
    EXPECT_EQ(largeOutput->maxResultBytes, 4096U);
    EXPECT_EQ(std::get<ReserveFailure>(directory.ReserveNode(Selection(first), 1025, now)), ReserveFailure::kNotFound);
    directory.Release(std::move(std::get<NodeLease>(largeInput)));
    directory.Release(std::move(std::get<NodeLease>(smallInput)));
}

TEST(WorkerReleaseDirectory, FullReportLimitPreservesSnapshotAndHeldCreditWhenExceeded)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-limit"};
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    const auto descriptor = Descriptor();
    auto report = Report(session, std::vector<PluginAdvertisement>(kMaxReportedPluginInstances - 1, descriptor));
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    ++report.reportSequence;
    report.instances.push_back(test::AdvertisePlugin(descriptor, session.instanceId, kMaxReportedPluginInstances - 1));
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    auto held = directory.ReserveNode(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
    const auto frozen = directory.FreezeReleases(now);
    const auto snapshot = directory.CaptureSnapshot();
    ASSERT_EQ(snapshot.size(), 1U);
    EXPECT_EQ(snapshot.front().Instances().size(), kMaxReportedPluginInstances);
    ++report.reportSequence;
    report.instances.push_back(test::AdvertisePlugin(descriptor, session.instanceId, kMaxReportedPluginInstances));
    EXPECT_FALSE(Apply(directory, report, now).accepted);
    EXPECT_EQ(directory.FreezeReleases(now), frozen);
    const auto unchanged = directory.CaptureSnapshot();
    ASSERT_EQ(unchanged.size(), 1U);
    EXPECT_EQ(unchanged.front().sequence, snapshot.front().sequence);
    EXPECT_EQ(unchanged.front().Instances().size(), kMaxReportedPluginInstances);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, now)), ReserveFailure::kCapacity
    );
    directory.Release(std::move(std::get<NodeLease>(held)));
    auto available = directory.ReserveNode(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
    directory.Release(std::move(std::get<NodeLease>(available)));
}

TEST(WorkerReleaseDirectory, ReservationKeepsOriginalInstanceFixedLimitsAfterDirectoryReplacement)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    constexpr std::size_t kMiB = 1024 * 1024;
    auto small = Descriptor();
    small.publishedLimits.maxResultBytes = 16 * kMiB;
    ASSERT_TRUE(Apply(directory, Report(node, {small}), now).accepted);
    auto reserved = directory.ReserveNode(Selection(small), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
    auto lease = std::get<NodeLease>(std::move(reserved));
    const auto instance = lease.Target().pluginInstanceId;
    auto large = small;
    large.publishedLimits.maxResultBytes = 32 * kMiB;
    ASSERT_TRUE(Apply(directory, Report(node, {large}), now).accepted);
    const auto oldTarget = lease.Target();
    EXPECT_EQ(oldTarget.operation.maxResultBytes, 16 * kMiB);
    EXPECT_EQ(oldTarget.pluginInstanceId, instance);
    auto next = directory.ReserveNode(Selection(large), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(next));
    const auto nextTarget = std::get<NodeLease>(next).Target();
    EXPECT_EQ(nextTarget.operation.maxResultBytes, 32 * kMiB);
    EXPECT_NE(nextTarget.pluginInstanceId, instance);
    directory.Release(std::move(lease));
    directory.Release(std::move(std::get<NodeLease>(next)));
}

TEST(WorkerReleaseDirectory, EqualLoadProfilesRotateWithoutResultCapacityPreference)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 4, now).result.accepted);
    auto inputSmall = Descriptor();
    inputSmall.publishedLimits.maxInputBytes = 16;
    auto outputSmall = Descriptor();
    outputSmall.publishedLimits.maxResultBytes = 16;
    const auto report = Report(node, {inputSmall, outputSmall});
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    auto first = directory.ReserveNode(Selection(inputSmall), 16, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(first));
    auto second = directory.ReserveNode(Selection(inputSmall), 16, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(second));
    EXPECT_NE(
        std::get<NodeLease>(first).Target().pluginInstanceId, std::get<NodeLease>(second).Target().pluginInstanceId
    );
    for (auto* result : {&first, &second}) {
        auto& lease = std::get<NodeLease>(*result);
        const auto target = lease.Target();
        const auto* limits = &target.operation;
        EXPECT_EQ(limits->operation.name, "echo.copy");
        const auto source = std::find_if(report.instances.begin(), report.instances.end(), [&](const auto& instance) {
            return instance.instanceId == target.pluginInstanceId;
        });
        ASSERT_NE(source, report.instances.end());
        EXPECT_EQ(*limits, source->advertisement.enabledOperations.front());
        EXPECT_EQ(target.release, source->advertisement.contract.release);
        directory.Release(std::move(lease));
    }
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(inputSmall), 1025, now)), ReserveFailure::kNotFound
    );
}

TEST(WorkerReleaseDirectory, WithdrawalAndSameUuidReappearanceKeepTheOutstandingSlot)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    auto report = Report(node, {Descriptor()});
    report.instances.front().advertisement.maxLiveSessions = 1;
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    auto held = directory.ReserveNode(Selection(Descriptor()), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
    ASSERT_TRUE(Apply(directory, Report(node, {}), now).accepted);
    report.reportSequence += 10;
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, now)), ReserveFailure::kCapacity
    );
    directory.Release(std::move(std::get<NodeLease>(held)));
    EXPECT_TRUE(std::holds_alternative<NodeLease>(directory.ReserveNode(Selection(Descriptor()), 1, now)));
}

TEST(WorkerReleaseDirectory, SameInstanceReportRequiresFrozenMetadataAndKeepsHeldCapacity)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    auto report = Report(node, {Descriptor()});
    report.instances.front().advertisement.maxLiveSessions = 1;
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    auto held = directory.ReserveNode(Selection(Descriptor()), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
    ++report.reportSequence;
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, now)), ReserveFailure::kCapacity
    );
    const std::vector<std::function<void(PluginInstanceAdvertisement&)>> changes{
        [](auto& instance) { instance.instanceName = "另一个展示名"; },
        [](auto& instance) { instance.rpcEndpoint = "127.0.0.1:20001"; },
        [](auto& instance) { instance.advertisement.enabledOperations.front().maxInputBytes = 512; },
    };
    for (const auto& change : changes) {
        auto changed = report;
        ++changed.reportSequence;
        change(changed.instances.front());
        EXPECT_FALSE(Apply(directory, changed, now).accepted);
    }
    directory.Release(std::move(std::get<NodeLease>(held)));
    auto fresh = directory.ReserveNode(Selection(Descriptor()), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(fresh));
    EXPECT_EQ(std::get<NodeLease>(fresh).Target().pluginInstanceId, report.instances.front().instanceId);
    directory.Release(std::move(std::get<NodeLease>(fresh)));
}

TEST(WorkerReleaseDirectory, RecoveringNodeWithdrawsOnlyItsRoutesWithoutAllocating)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity expired{"127.0.0.1:1", "node-expired"};
    const NodeSessionIdentity live{"127.0.0.1:2", "node-live"};
    const auto liveAt = now + std::chrono::milliseconds(5);
    ASSERT_TRUE(directory.RegisterNode(expired.endpoint, expired.instanceId, 4, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(live.endpoint, live.instanceId, 4, liveAt).result.accepted);

    auto shared = Descriptor();
    shared.contract.release.pluginId += "." + std::string(40, 'x');
    auto withdrawn = shared;
    withdrawn.contract.release.version = "2.0";
    auto unrelated = Descriptor();
    ASSERT_TRUE(Apply(directory, Report(expired, {shared, withdrawn, shared}), now).accepted);
    ASSERT_TRUE(Apply(directory, Report(live, {shared, unrelated}), liveAt).accepted);

    const auto recoveryAt = now + std::chrono::milliseconds(11);
    NodeRegistrationChange recovered;
    {
        allocation_failure::Scope failNextAllocation(0);
        recovered = directory.RegisterNode(expired.endpoint, expired.instanceId, 4, recoveryAt);
    }
    ASSERT_TRUE(recovered.result.accepted);
    const auto frozen = directory.FreezeReleases(recoveryAt);
    EXPECT_EQ(frozen->at(shared.contract.release.pluginId), shared.contract.release);
    auto missing = directory.ReserveNode(Selection(withdrawn), 1, recoveryAt);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(missing));
    EXPECT_EQ(std::get<ReserveFailure>(missing), ReserveFailure::kNotFound);
    for (const auto* descriptor : {&shared, &unrelated}) {
        auto selected = directory.ReserveNode(Selection(*descriptor), 1, recoveryAt);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(selected));
        auto& lease = std::get<NodeLease>(selected);
        EXPECT_EQ(lease.Target().nodeInstanceId, live.instanceId);
        directory.Release(std::move(lease));
    }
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
    ASSERT_TRUE(Apply(directory, Report(first, {descriptor}), now).accepted);
    auto changed = descriptor;
    changed.contract.release.version += "+other";
    EXPECT_FALSE(Apply(directory, Report(second, {changed}), now).accepted);
    changed = descriptor;
    changed.contract.operations.front().outputEncoding = PayloadEncoding::kProtobuf;
    changed.contract.operations.front().outputEncodings = {PayloadEncoding::kProtobuf};
    EXPECT_FALSE(Apply(directory, Report(first, {descriptor, changed}), now).accepted);
    auto result = directory.ReserveNode(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(result));
    if (auto* lease = std::get_if<NodeLease>(&result)) {
        EXPECT_EQ(lease->Target().endpoint, first.endpoint);
        directory.Release(std::move(*lease));
    }
}

TEST(WorkerReleaseDirectory, DiscoveryLimitsDistinctProfilesAndFiltersBeforeAllocating)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity first{"127.0.0.1:1", "worker-1"};
    const NodeSessionIdentity second{"127.0.0.1:2", "worker-2"};
    ASSERT_TRUE(directory.RegisterNode(first.endpoint, first.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(second.endpoint, second.instanceId, 2, now).result.accepted);
    auto original = Descriptor();
    ASSERT_TRUE(Apply(directory, Report(first, {original}), now).accepted);
    ASSERT_TRUE(Apply(directory, Report(second, {original}), now).accepted);
    const auto duplicate = directory.ListPluginPublications(now, 1);
    ASSERT_TRUE(std::holds_alternative<std::vector<AvailablePluginPublication>>(duplicate));
    EXPECT_EQ(std::get<std::vector<AvailablePluginPublication>>(duplicate).size(), 1U);
    auto another = original;
    another.contract.release.pluginId = "test.another";
    ASSERT_TRUE(Apply(directory, Report(second, {original, another}), now).accepted);
    EXPECT_TRUE(std::holds_alternative<PluginDiscoveryFailure>(directory.ListPluginPublications(now, 1)));
    EXPECT_EQ(std::get<std::vector<AvailablePluginPublication>>(directory.ListPluginPublications(now, 2)).size(), 2U);
    const auto filtered = directory.ListPluginPublications(now, 1, original.contract.release.pluginId);
    ASSERT_TRUE(std::holds_alternative<std::vector<AvailablePluginPublication>>(filtered));
    EXPECT_EQ(std::get<std::vector<AvailablePluginPublication>>(filtered).front().release.pluginId, "test.echo");
    EXPECT_TRUE(
        std::get<std::vector<AvailablePluginPublication>>(directory.ListPluginPublications(now, 0, "absent")).empty()
    );
    EXPECT_TRUE(std::holds_alternative<PluginDiscoveryFailure>(directory.ListPluginPublications(now, 0)));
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
    anotherVersion.contract.release.version = "2.0";
    ASSERT_TRUE(Apply(directory, Report(first, {original, anotherVersion}), now).accepted);
    ASSERT_TRUE(Apply(directory, Report(second, {renamed}), now).accepted);
    const auto available =
        std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(now));
    ASSERT_EQ(available.size(), 2U);
    EXPECT_EQ(available.front().displayName, "Alpha");
    auto result = directory.ReserveNode(Selection(anotherVersion), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(result));
    if (auto* lease = std::get_if<NodeLease>(&result)) {
        EXPECT_EQ(lease->Target().endpoint, first.endpoint);
        EXPECT_EQ(lease->Target().release.version, "2.0");
        directory.Release(std::move(*lease));
    }
}

TEST(WorkerReleaseDirectory, EmptyReportRemovesRoutesAndStaleWorkerCannotReplaceNewSnapshot)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {descriptor}), now).accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {}), now).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, now)), ReserveFailure::kNotFound
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, "worker-2", 2, now).result.accepted);
    EXPECT_FALSE(Apply(directory, Report(session, {descriptor}), now).accepted);
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(now)).empty());
}

TEST(WorkerReleaseDirectory, ReservationsRespectCapacityAndReleaseTargetsOriginalWorkerAfterReplacement)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {descriptor}), now).accepted);
    auto result = directory.ReserveNode(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(result));
    auto* oldLease = std::get_if<NodeLease>(&result);
    if (!oldLease) {
        return;
    }
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, now)), ReserveFailure::kCapacity
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, "worker-2", 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report({session.endpoint, "worker-2"}, {descriptor}), now).accepted);
    auto current = directory.ReserveNode(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(current));
    EXPECT_EQ(oldLease->Target().nodeInstanceId, "worker-1");
    directory.Release(std::move(*oldLease));
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, now)), ReserveFailure::kCapacity
    );
    EXPECT_TRUE(oldLease->Target().nodeInstanceId.empty());
    if (auto* lease = std::get_if<NodeLease>(&current)) {
        directory.Release(std::move(*lease));
    }
}

TEST(WorkerReleaseDirectory, ExpiredWorkerDescriptorsAndRoutesAreUnavailableBeforeSweep)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {descriptor}), now).accepted);
    const auto expired = now + std::chrono::milliseconds(11);
    EXPECT_TRUE(
        std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(expired)).empty()
    );
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, expired)), ReserveFailure::kNotFound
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
    ASSERT_TRUE(Apply(directory, oldReport, now).accepted);
    auto removed = Report(session, {});
    removed.reportSequence = 11;
    ASSERT_TRUE(Apply(directory, removed, now).accepted);
    EXPECT_FALSE(Apply(directory, oldReport, now).accepted);
    EXPECT_FALSE(Apply(directory, removed, now).accepted);
    oldReport.reportSequence = 0;
    EXPECT_FALSE(Apply(directory, oldReport, now).accepted);
    EXPECT_TRUE(std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(now)).empty());
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, "worker-2", 2, now).result.accepted);
    oldReport.session.instanceId = "worker-2";
    oldReport.reportSequence = 1;
    EXPECT_TRUE(Apply(directory, oldReport, now).accepted);
}

TEST(WorkerReleaseDirectory, NarrowAdmissionPreservesSeparateCapacityAndExpiredSessionRules)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto first = Descriptor();
    first.publishedLimits.maxInputBytes = 16;
    auto second = Descriptor();
    second.publishedLimits.maxResultBytes = 16;
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {first, second}), now).accepted);
    const auto invalid = directory.CheckAdmission(Selection(first), 1025, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(invalid));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(invalid), NodeAdmissionFailure::kCapacityUnsupported);
    const auto valid = directory.CheckAdmission(Selection(first), 16, now);
    ASSERT_TRUE(std::holds_alternative<PluginOperation>(valid));
    EXPECT_EQ(std::get<PluginOperation>(valid), first.contract.operations.front());
    const auto expired = directory.CheckAdmission(Selection(first), 1, now + std::chrono::milliseconds(11));
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(expired));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(expired), NodeAdmissionFailure::kContractNotFound);
}

TEST(WorkerReleaseDirectory, AdmissionDistinguishesMissingContractFromDisabledOperation)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto descriptor = Descriptor();
    descriptor.contract.operations.push_back({"echo.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    auto report = Report(session, {descriptor});
    report.instances.front().advertisement.enabledOperations.erase(
        report.instances.front().advertisement.enabledOperations.begin()
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    const auto disabled = directory.CheckAdmission(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(disabled));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(disabled), NodeAdmissionFailure::kOperationDisabled);

    auto selection = Selection(descriptor);
    selection.operation = "echo.missing";
    const auto missingOperation = directory.CheckAdmission(selection, 1, now);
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
    ASSERT_TRUE(Apply(directory, Report(session, {descriptor}), now).accepted);
    EXPECT_TRUE(std::holds_alternative<PluginOperation>(directory.CheckAdmission(Selection(descriptor), 1, now)));
    auto reserved = directory.ReserveNode(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
    EXPECT_TRUE(std::holds_alternative<PluginOperation>(directory.CheckAdmission(Selection(descriptor), 1, now)));
    const auto exhausted = directory.ReserveNode(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<ReserveFailure>(exhausted));
    EXPECT_EQ(std::get<ReserveFailure>(exhausted), ReserveFailure::kCapacity);
    directory.Release(std::move(std::get<NodeLease>(reserved)));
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
    ASSERT_TRUE(Apply(directory, Report(first, {original}), now).accepted);
    auto alias = original;
    alias.contract.release.version = "1.0.0";
    EXPECT_FALSE(Apply(directory, Report(second, {alias}), now).accepted);
    EXPECT_FALSE(Apply(directory, Report(second, {original, alias}), now).accepted);
    auto reserved = directory.ReserveNode(Selection(original), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
    directory.Release(std::move(std::get<NodeLease>(reserved)));
    EXPECT_TRUE(Apply(directory, Report(second, {original}), now).accepted);
}

TEST(WorkerReleaseDirectory, InvalidVersionReportCannotReplaceValidatedFrozenSnapshot)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {descriptor}), now).accepted);
    const auto frozen = directory.FreezeReleases(now);
    ASSERT_EQ(frozen->at(descriptor.contract.release.pluginId), descriptor.contract.release);
    auto invalid = descriptor;
    invalid.contract.release.version = "not-a-version";
    EXPECT_FALSE(Apply(directory, Report(session, {invalid}), now).accepted);
    EXPECT_EQ(directory.FreezeReleases(now), frozen);
    const auto prepared =
        directory.PrepareRoot({descriptor.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096}, now);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(prepared));
    EXPECT_EQ(std::get<RootSelection>(prepared).selection.release, descriptor.contract.release);
}

TEST(WorkerReleaseDirectory, HighestSemanticVersionDoesNotFallBackForOperationOrCapacity)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    auto lower = Descriptor();
    lower.contract.release.version = "1.9.0";
    auto higher = lower;
    higher.contract.release.version = "1.10.0";
    higher.contract.operations.front().name = "echo.other";
    const NodeSessionIdentity lowerSession{"127.0.0.1:1", "lower-node"};
    const NodeSessionIdentity higherSession{"127.0.0.1:2", "higher-node"};
    ASSERT_TRUE(directory.RegisterNode(lowerSession.endpoint, lowerSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(higherSession.endpoint, higherSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(lowerSession, {lower}), now).accepted);
    ASSERT_TRUE(Apply(directory, Report(higherSession, {higher}), now).accepted);
    const auto frozen = directory.FreezeReleases(now);
    ASSERT_TRUE(frozen);
    ASSERT_EQ(frozen->at(lower.contract.release.pluginId).version, "1.10.0");
    const PluginSelection selection{frozen->at(lower.contract.release.pluginId), "echo.copy"};
    const auto missing = directory.CheckAdmission(selection, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(missing));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(missing), NodeAdmissionFailure::kContractNotFound);
    const auto prepared =
        directory.PrepareRoot({lower.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096}, now);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(prepared));
    EXPECT_EQ(std::get<RootSelection>(prepared).selection.release, higher.contract.release);

    auto newest = lower;
    newest.contract.release.version = "2.0.0";
    newest.publishedLimits.maxInputBytes = 1;
    const NodeSessionIdentity newestSession{"127.0.0.1:3", "newest-node"};
    ASSERT_TRUE(directory.RegisterNode(newestSession.endpoint, newestSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(newestSession, {newest}), now).accepted);
    const auto current = directory.FreezeReleases(now);
    ASSERT_EQ(current->at(lower.contract.release.pluginId).version, "2.0.0");
    const PluginSelection tooLarge{current->at(lower.contract.release.pluginId), "echo.copy"};
    const auto unsupported = directory.CheckAdmission(tooLarge, 2, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(unsupported));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(unsupported), NodeAdmissionFailure::kCapacityUnsupported);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PrepareRoot({lower.contract.release.pluginId, PayloadEncoding::kJson, 2, 4096}, now)
        ),
        RootSelectionFailure::kCapacityUnsupported
    );
    EXPECT_EQ(frozen->at(lower.contract.release.pluginId).version, "1.10.0");
}

TEST(WorkerReleaseDirectory, PrepareRootReturnsSoleRegisteredOperationAcrossInstances)
{
    for (const auto* operationName : {"model.invoke", "single_operation"}) {
        NodeDirectory directory(std::chrono::seconds(10));
        const NodeServiceTimePoint now{};
        const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
        auto descriptor = Descriptor();
        descriptor.contract.operations.front().name = operationName;
        auto report = Report(session, {descriptor, descriptor});
        ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
        ASSERT_TRUE(Apply(directory, report, now).accepted);
        const auto prepared =
            directory.PrepareRoot({descriptor.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096}, now);
        ASSERT_TRUE(std::holds_alternative<RootSelection>(prepared));
        const auto& selected = std::get<RootSelection>(prepared);
        EXPECT_EQ(selected.operation, descriptor.contract.operations.front());
        EXPECT_EQ(selected.releases->at(descriptor.contract.release.pluginId), selected.selection.release);
    }
}

TEST(WorkerReleaseDirectory, DiscoveryIncludesEveryEnabledRegisteredOperationAcrossInstances)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto descriptor = Descriptor();
    descriptor.contract.operations.push_back({"solve", PayloadEncoding::kJson, PayloadEncoding::kJson});
    descriptor.contract.operations.push_back({"disabled", PayloadEncoding::kJson, PayloadEncoding::kJson});
    auto report = Report(session, {descriptor, descriptor});
    report.instances[0].advertisement.enabledOperations = {
        {*FindPluginOperation(report.instances[0].advertisement.contract.operations, "echo.copy"), 1024, 2048}
    };
    report.instances[1].advertisement.enabledOperations = {
        {*FindPluginOperation(report.instances[1].advertisement.contract.operations, "solve"), 1024, 2048}
    };
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    const auto discovered =
        std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(now));
    ASSERT_EQ(discovered.size(), 1U);
    ASSERT_EQ(discovered.front().operations.size(), 2U);
    EXPECT_NE(FindPluginOperation(discovered.front().operations, "echo.copy"), nullptr);
    EXPECT_NE(FindPluginOperation(discovered.front().operations, "solve"), nullptr);
    EXPECT_EQ(FindPluginOperation(discovered.front().operations, "disabled"), nullptr);
    const auto snapshot = directory.CaptureSnapshot();
    ASSERT_EQ(snapshot.size(), 1U);
    ASSERT_EQ(snapshot.front().Instances().size(), 2U);
    EXPECT_EQ(snapshot.front().Instances().front().advertisement.contract.operations, descriptor.contract.operations);
    EXPECT_TRUE(std::holds_alternative<NodeAdmissionFailure>(
        directory.CheckAdmission({descriptor.contract.release, "disabled"}, 1, now)
    ));
    EXPECT_TRUE(std::holds_alternative<NodeAdmissionFailure>(
        directory.CheckAdmission({descriptor.contract.release, "unregistered"}, 1, now)
    ));
}

TEST(WorkerReleaseDirectory, DiscoveryOrdersDisjointEnabledSubsetsByTheCompleteContract)
{
    for (const auto operationCount : {1U, 3U, 64U}) {
        for (const bool separateNodes : {false, true}) {
            for (const bool reversed : {false, true}) {
                SCOPED_TRACE(operationCount);
                SCOPED_TRACE(separateNodes);
                SCOPED_TRACE(reversed);
                NodeDirectory directory(std::chrono::seconds(10));
                const NodeServiceTimePoint now{};
                const NodeSessionIdentity first{"127.0.0.1:1", "worker-1"};
                const NodeSessionIdentity second{"127.0.0.1:2", "worker-2"};
                auto publication = Descriptor();
                publication.contract.operations.clear();
                for (std::size_t index = 0; index < operationCount; ++index) {
                    publication.contract.operations.push_back(
                        {"operation." + std::to_string(index), PayloadEncoding::kJson, PayloadEncoding::kBinary}
                    );
                }
                auto report = Report(first, {publication, publication});
                report.instances.front().advertisement.enabledOperations = {
                    {publication.contract.operations.back(), 1024, 2048}
                };
                report.instances.back().advertisement.enabledOperations = {
                    {publication.contract.operations.front(), 1024, 2048}
                };
                if (separateNodes) {
                    NodePluginReport other{second, {report.instances.back()}, report.reportSequence};
                    report.instances.pop_back();
                    for (const auto& session : reversed ? std::vector<NodeSessionIdentity>{second, first}
                                                        : std::vector<NodeSessionIdentity>{first, second}) {
                        ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted
                        );
                        ASSERT_TRUE(Apply(directory, session == first ? report : other, now).accepted);
                    }
                } else {
                    if (reversed) {
                        std::reverse(report.instances.begin(), report.instances.end());
                    }
                    ASSERT_TRUE(directory.RegisterNode(first.endpoint, first.instanceId, 2, now).result.accepted);
                    ASSERT_TRUE(Apply(directory, report, now).accepted);
                }
                const auto discovered =
                    std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(now));
                ASSERT_EQ(discovered.size(), 1U);
                std::vector<PluginOperation> expected{publication.contract.operations.front()};
                if (operationCount != 1) {
                    expected.push_back(publication.contract.operations.back());
                }
                EXPECT_EQ(discovered.front().operations, expected);
            }
        }
    }
}

TEST(WorkerReleaseDirectory, AdmissionAggregatesMixedFailuresIndependentlyOfInstanceOrder)
{
    for (const bool separateNodes : {false, true}) {
        for (const bool reversed : {false, true}) {
            SCOPED_TRACE(separateNodes);
            SCOPED_TRACE(reversed);
            NodeDirectory directory(std::chrono::milliseconds(10));
            const NodeServiceTimePoint now{};
            const NodeSessionIdentity first{"127.0.0.1:1", "worker-1"};
            const NodeSessionIdentity second{"127.0.0.1:2", "worker-2"};
            auto publication = Descriptor();
            publication.contract.operations.push_back({"other", PayloadEncoding::kJson, PayloadEncoding::kJson});
            auto report = Report(first, {publication, publication});
            report.instances.front().advertisement.enabledOperations = {
                {publication.contract.operations.back(), 1024, 2048}
            };
            report.instances.back().advertisement.enabledOperations = {
                {publication.contract.operations.front(), 1, 2048}
            };
            if (separateNodes) {
                NodePluginReport other{second, {report.instances.back()}, report.reportSequence};
                report.instances.pop_back();
                for (const auto& session : reversed ? std::vector<NodeSessionIdentity>{second, first}
                                                    : std::vector<NodeSessionIdentity>{first, second}) {
                    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 2, now).result.accepted);
                    ASSERT_TRUE(Apply(directory, session == first ? report : other, now).accepted);
                }
            } else {
                if (reversed) {
                    std::reverse(report.instances.begin(), report.instances.end());
                }
                ASSERT_TRUE(directory.RegisterNode(first.endpoint, first.instanceId, 2, now).result.accepted);
                ASSERT_TRUE(Apply(directory, report, now).accepted);
            }
            const auto rejected = directory.CheckAdmission(Selection(publication), 2, now);
            ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(rejected));
            EXPECT_EQ(std::get<NodeAdmissionFailure>(rejected), NodeAdmissionFailure::kCapacityUnsupported);
            EXPECT_TRUE(std::holds_alternative<PluginOperation>(directory.CheckAdmission(Selection(publication), 1, now)
            ));
            const auto expired =
                directory.CheckAdmission(Selection(publication), 1, now + std::chrono::milliseconds(11));
            ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(expired));
            EXPECT_EQ(std::get<NodeAdmissionFailure>(expired), NodeAdmissionFailure::kContractNotFound);
            auto accepting = test::AdvertisePlugin(publication, first.instanceId, 2);
            accepting.advertisement.enabledOperations = {{publication.contract.operations.front(), 2, 2048}};
            report.instances.push_back(std::move(accepting));
            ++report.reportSequence;
            ASSERT_TRUE(Apply(directory, report, now).accepted);
            EXPECT_TRUE(std::holds_alternative<PluginOperation>(directory.CheckAdmission(Selection(publication), 2, now)
            ));
        }
    }
}

TEST(WorkerReleaseDirectory, DiscoveryPreservesContractOrderDespiteDifferentEnabledConfigurationOrder)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto publication = Descriptor();
    publication.contract.operations.push_back({"solve", PayloadEncoding::kJson, PayloadEncoding::kBinary});
    auto report = Report(session, {publication});
    auto& enabled = report.instances.front().advertisement.enabledOperations;
    std::reverse(enabled.begin(), enabled.end());
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    const auto discovered =
        std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(now));
    ASSERT_EQ(discovered.size(), 1U);
    EXPECT_EQ(discovered.front().operations, publication.contract.operations);
    const auto snapshot = directory.CaptureSnapshot();
    ASSERT_EQ(snapshot.size(), 1U);
    EXPECT_EQ(snapshot.front().Instances().front().advertisement.enabledOperations, enabled);
    EXPECT_EQ(snapshot.front().Instances().front().advertisement.contract, publication.contract);
}

TEST(WorkerReleaseDirectory, PrepareRootPrefersCanonicalContractEvenWhenDisabled)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto descriptor = Descriptor();
    descriptor.contract.operations.push_back({"calculate", PayloadEncoding::kBinary, PayloadEncoding::kBinary});
    auto report = Report(session, {descriptor});
    report.instances.front().advertisement.enabledOperations.pop_back();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PrepareRoot({descriptor.contract.release.pluginId, PayloadEncoding::kBinary, 1, 4096}, now)
        ),
        RootSelectionFailure::kCapacityUnsupported
    );
    const auto admission = directory.CheckAdmission({descriptor.contract.release, "calculate"}, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(admission));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(admission), NodeAdmissionFailure::kOperationDisabled);
}

TEST(WorkerReleaseDirectory, PrepareRootRejectsMultipleNamesDespiteDisjointEnabledSubsets)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto descriptor = Descriptor();
    descriptor.contract.operations.push_back({"echo.other", PayloadEncoding::kJson, PayloadEncoding::kBinary});
    auto report = Report(session, {descriptor, descriptor});
    report.instances.front().advertisement.enabledOperations.pop_back();
    report.instances.back().advertisement.enabledOperations.erase(
        report.instances.back().advertisement.enabledOperations.begin()
    );
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PrepareRoot({descriptor.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096}, now)
        ),
        RootSelectionFailure::kNoDefaultOperation
    );
}

TEST(WorkerReleaseDirectory, PrepareRootAcceptsRegisteredOperationAndRejectsUnavailableReleaseOrEncoding)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    auto descriptor = Descriptor();
    descriptor.contract.operations.front().name = "calculate";
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {descriptor}), now).accepted);
    EXPECT_TRUE(std::holds_alternative<RootSelection>(
        directory.PrepareRoot({descriptor.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096}, now)
    ));
    EXPECT_EQ(
        std::get<RootSelectionFailure>(directory.PrepareRoot(
            {descriptor.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096}, now + std::chrono::seconds(11)
        )),
        RootSelectionFailure::kReleaseNotFound
    );
    EXPECT_EQ(
        std::get<RootSelectionFailure>(directory.PrepareRoot({"test.missing", PayloadEncoding::kJson, 1, 4096}, now)),
        RootSelectionFailure::kReleaseNotFound
    );
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PrepareRoot({descriptor.contract.release.pluginId, PayloadEncoding::kBinary, 1, 4096}, now)
        ),
        RootSelectionFailure::kEncodingMismatch
    );
}

TEST(WorkerReleaseDirectory, PrepareRootDoesNotFallBackFromSelectedOrExpiredRelease)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity lowerSession{"127.0.0.1:1", "lower-node"};
    const NodeSessionIdentity higherSession{"127.0.0.1:2", "higher-node"};
    const auto lower = Descriptor();
    auto higher = lower;
    higher.contract.release.version = "2.0";
    higher.contract.operations.push_back({"echo.other", PayloadEncoding::kJson, PayloadEncoding::kJson});
    ASSERT_TRUE(directory.RegisterNode(lowerSession.endpoint, lowerSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(higherSession.endpoint, higherSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(lowerSession, {lower}), now).accepted);
    ASSERT_TRUE(Apply(directory, Report(higherSession, {higher}), now).accepted);
    const auto frozen = directory.FreezeReleases(now);
    ASSERT_EQ(frozen->at(lower.contract.release.pluginId), higher.contract.release);
    EXPECT_EQ(
        std::get<RootSelectionFailure>(
            directory.PrepareRoot({lower.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096}, now)
        ),
        RootSelectionFailure::kNoDefaultOperation
    );
    ASSERT_TRUE(directory.TouchNode(lowerSession, now + std::chrono::milliseconds(6)));
    const auto expired = now + std::chrono::milliseconds(11);
    const auto prepared =
        directory.PrepareRoot({lower.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096}, expired);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(prepared));
    EXPECT_EQ(std::get<RootSelection>(prepared).selection.release, lower.contract.release);
    EXPECT_EQ(frozen->at(lower.contract.release.pluginId), higher.contract.release);
    EXPECT_EQ(directory.FreezeReleases(expired)->at(lower.contract.release.pluginId), lower.contract.release);
}

TEST(WorkerReleaseDirectory, FrozenSnapshotSurvivesNewPublicationAndExpiredReleaseFails)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "worker-1"};
    const auto descriptor = Descriptor();
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {descriptor}), now).accepted);
    const auto frozen = directory.FreezeReleases(now);
    EXPECT_EQ(directory.FreezeReleases(now), frozen);
    const auto expired = now + std::chrono::milliseconds(11);
    EXPECT_TRUE(directory.FreezeReleases(expired)->empty());
    EXPECT_EQ(frozen->at(descriptor.contract.release.pluginId), descriptor.contract.release);
    const auto unavailable =
        directory.CheckAdmission({frozen->at(descriptor.contract.release.pluginId), "echo.copy"}, 1, expired);
    ASSERT_TRUE(std::holds_alternative<NodeAdmissionFailure>(unavailable));
    EXPECT_EQ(std::get<NodeAdmissionFailure>(unavailable), NodeAdmissionFailure::kContractNotFound);
}

TEST(WorkerReleaseDirectory, ReservationsUseLiveSessionsAndLeaveActivityCapacityToTheExecutionNode)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"node", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 64, now).result.accepted);
    auto descriptor = Descriptor();
    descriptor.publishedLimits.maxActiveExecutions = 4;
    auto report = Report(node, {descriptor, descriptor});
    report.instances[0].advertisement.maxActiveExecutions = 1;
    report.instances[1].advertisement.maxActiveExecutions = 4;
    report.instances[0].advertisement.maxLiveSessions = 2;
    report.instances[1].advertisement.maxLiveSessions = 4;
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    std::vector<NodeLease> leases;
    std::size_t small = 0;
    std::size_t large = 0;
    for (std::size_t index = 0; index < 6; ++index) {
        auto reserved = directory.ReserveNode(Selection(descriptor), 1, now);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(reserved));
        leases.push_back(std::get<NodeLease>(std::move(reserved)));
        if (leases.back().Target().pluginInstanceId == report.instances[0].instanceId) {
            ++small;
        } else {
            ++large;
        }
    }
    EXPECT_EQ(small, 2U);
    EXPECT_EQ(large, 4U);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, now)), ReserveFailure::kCapacity
    );
    for (auto& lease : leases) {
        directory.Release(std::move(lease));
    }
}

TEST(WorkerReleaseDirectory, BusyPluginDoesNotConsumeAnotherPluginsSessionCapacity)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"node", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 64, now).result.accepted);
    auto first = Descriptor();
    auto second = first;
    second.contract.release.pluginId = "test.other";
    ASSERT_TRUE(Apply(directory, Report(node, {first, second}), now).accepted);
    auto busy = directory.ReserveNode(Selection(first), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(busy));
    EXPECT_EQ(std::get<ReserveFailure>(directory.ReserveNode(Selection(first), 1, now)), ReserveFailure::kCapacity);
    auto available = directory.ReserveNode(Selection(second), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
    directory.Release(std::move(std::get<NodeLease>(busy)));
    directory.Release(std::move(std::get<NodeLease>(available)));
}

TEST(WorkerReleaseDirectory, EveryOperationReservesTheSameSessionCapacity)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"node", "node-1"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 64, now).result.accepted);
    auto first = Descriptor();
    first.publishedLimits.maxActiveExecutions = 4;
    first.contract.operations.push_back({"flow", PayloadEncoding::kJson, PayloadEncoding::kJson});
    auto second = Descriptor();
    second.contract.release.pluginId = "test.other";
    second.publishedLimits.maxActiveExecutions = 4;
    ASSERT_TRUE(Apply(directory, Report(node, {first, second}), now).accepted);
    auto compute = directory.ReserveNode(Selection(first), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(compute));
    auto other = directory.ReserveNode(Selection(second), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(other));
    auto workflow = directory.ReserveNode({first.contract.release, "flow"}, 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(workflow));
    directory.Release(std::move(std::get<NodeLease>(workflow)));
    directory.Release(std::move(std::get<NodeLease>(compute)));
    directory.Release(std::move(std::get<NodeLease>(other)));
    auto resumed = directory.ReserveNode(Selection(second), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(resumed));
    directory.Release(std::move(std::get<NodeLease>(resumed)));
}

}  // namespace
}  // namespace dcp

namespace dcp {
namespace {
TEST(WorkerReleaseDirectory, ExpiredHeartbeatAndReportRequireRegistrationAndCompleteReport)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const auto expired = now + std::chrono::milliseconds(11);
    const NodeSessionIdentity node{"127.0.0.1:1", "node-a"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 1, now).result.accepted);
    auto report = Report(node, {Descriptor()});
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    EXPECT_FALSE(directory.TouchNode(node, expired));
    ++report.reportSequence;
    EXPECT_FALSE(Apply(directory, report, expired).accepted);
    const auto registered = directory.RegisterNode(node.endpoint, node.instanceId, 1, expired);
    EXPECT_TRUE(registered.result.accepted);
    EXPECT_TRUE(registered.directoryChanged);
    ASSERT_EQ(directory.CaptureSnapshot().size(), 1U);
    EXPECT_FALSE(directory.CaptureSnapshot().front().online);
    EXPECT_TRUE(
        std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(expired)).empty()
    );
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, expired)), ReserveFailure::kNotFound
    );
    ASSERT_TRUE(Apply(directory, report, expired).accepted);
    EXPECT_TRUE(directory.CaptureSnapshot().front().online);
    auto lease = directory.ReserveNode(Selection(Descriptor()), 1, expired);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(lease));
    directory.Release(std::move(std::get<NodeLease>(lease)));
}

TEST(WorkerReleaseDirectory, UnsweptRecoveryRechecksConflictingOnlineContracts)
{
    const NodeServiceTimePoint now{};
    const auto expired = now + std::chrono::milliseconds(11);
    const NodeSessionIdentity first{"127.0.0.1:1", "node-a"};
    const NodeSessionIdentity second{"127.0.0.1:2", "node-b"};
    for (const bool changeVersion : {false, true}) {
        SCOPED_TRACE(changeVersion);
        NodeDirectory directory(std::chrono::milliseconds(10));
        const auto original = Descriptor();
        auto conflicting = original;
        if (changeVersion) {
            conflicting.contract.release.version = "1.0.0";
        } else {
            conflicting.contract.operations.front().outputEncoding = PayloadEncoding::kBinary;
            conflicting.contract.operations.front().outputEncodings = {PayloadEncoding::kBinary};
        }
        ASSERT_TRUE(directory.RegisterNode(first.endpoint, first.instanceId, 1, now).result.accepted);
        ASSERT_TRUE(Apply(directory, Report(first, {original}), now).accepted);
        ASSERT_TRUE(directory.RegisterNode(second.endpoint, second.instanceId, 1, expired).result.accepted);
        ASSERT_TRUE(Apply(directory, Report(second, {conflicting}), expired).accepted);
        ASSERT_TRUE(directory.RegisterNode(first.endpoint, first.instanceId, 1, expired).result.accepted);
        EXPECT_FALSE(Apply(directory, Report(first, {original}), expired).accepted);
        const auto listed =
            std::get<std::vector<dcp::AvailablePluginPublication>>(directory.ListPluginPublications(expired));
        ASSERT_EQ(listed.size(), 1U);
        EXPECT_EQ(listed.front().release, conflicting.contract.release);
        EXPECT_EQ(listed.front().operations, conflicting.contract.operations);
        EXPECT_EQ(listed.front().displayName, conflicting.displayName);
        EXPECT_EQ(listed.front().publishedLimits, conflicting.publishedLimits);
        EXPECT_FALSE(directory.CaptureSnapshot().empty());
        auto lease = directory.ReserveNode(Selection(conflicting), 1, expired);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(lease));
        EXPECT_EQ(std::get<NodeLease>(lease).Target().nodeInstanceId, second.instanceId);
        directory.Release(std::move(std::get<NodeLease>(lease)));
    }
}

TEST(WorkerReleaseDirectory, RecoveryBeforeOrAfterSweepKeepsOriginalCapacityCredit)
{
    const NodeServiceTimePoint now{};
    const auto expired = now + std::chrono::milliseconds(11);
    const NodeSessionIdentity node{"127.0.0.1:1", "node-a"};
    for (const bool sweep : {false, true}) {
        SCOPED_TRACE(sweep);
        NodeDirectory directory(std::chrono::milliseconds(10));
        ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 1, now).result.accepted);
        auto report = Report(node, {Descriptor()});
        report.instances.front().advertisement.maxLiveSessions = 1;
        ASSERT_TRUE(Apply(directory, report, now).accepted);
        auto held = directory.ReserveNode(Selection(Descriptor()), 1, now);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
        if (sweep) {
            ASSERT_EQ(directory.ExpireSessions(expired).size(), 1U);
        }
        ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 1, expired).result.accepted);
        ++report.reportSequence;
        ASSERT_TRUE(Apply(directory, report, expired).accepted);
        EXPECT_EQ(
            std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, expired)),
            ReserveFailure::kCapacity
        );
        directory.Release(std::move(std::get<NodeLease>(held)));
        auto available = directory.ReserveNode(Selection(Descriptor()), 1, expired);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
        directory.Release(std::move(std::get<NodeLease>(available)));
    }
}
}  // namespace
}  // namespace dcp

namespace dcp {
namespace {
TEST(WorkerReleaseDirectory, SweptRecoveryAppliesLowerCapacityWithoutResettingOutstandingCredit)
{
    NodeDirectory directory(std::chrono::milliseconds(10));
    const NodeServiceTimePoint now{};
    const auto expired = now + std::chrono::milliseconds(11);
    const NodeSessionIdentity node{"127.0.0.1:1", "node-a"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    auto descriptor = Descriptor();
    descriptor.publishedLimits.maxActiveExecutions = 3;
    auto report = Report(node, {descriptor});
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    auto held = directory.ReserveNode(Selection(descriptor), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
    ASSERT_EQ(directory.ExpireSessions(expired).size(), 1U);
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 1, expired).result.accepted);
    ++report.reportSequence;
    ASSERT_TRUE(Apply(directory, report, expired).accepted);
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, expired)), ReserveFailure::kCapacity
    );
    directory.Release(std::move(std::get<NodeLease>(held)));
    auto available = directory.ReserveNode(Selection(descriptor), 1, expired);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(descriptor), 1, expired)), ReserveFailure::kCapacity
    );
    directory.Release(std::move(std::get<NodeLease>(available)));
}
}  // namespace
}  // namespace dcp

namespace dcp {
namespace {
TEST(WorkerReleaseDirectory, MovedAndConsumedLeaseCannotReturnAnotherReservationsCredit)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity node{"127.0.0.1:1", "node"};
    ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 2, now).result.accepted);
    auto descriptor = Descriptor();
    descriptor.publishedLimits.maxActiveExecutions = 2;
    auto report = Report(node, {descriptor});
    report.instances.front().advertisement.maxLiveSessions = 2;
    report.instances.front().advertisement.maxActiveExecutions = 2;
    ASSERT_TRUE(Apply(directory, report, now).accepted);
    auto first = directory.ReserveNode(Selection(Descriptor()), 1, now);
    auto second = directory.ReserveNode(Selection(Descriptor()), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(first));
    ASSERT_TRUE(std::holds_alternative<NodeLease>(second));
    auto lease = std::get<NodeLease>(std::move(first));
    EXPECT_TRUE(std::get<NodeLease>(first).Target().endpoint.empty());
    directory.Release(std::move(std::get<NodeLease>(first)));
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, now)), ReserveFailure::kCapacity
    );
    directory.Release(std::move(lease));
    auto third = directory.ReserveNode(Selection(Descriptor()), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(third));
    // 刻意重复消费已清空的令牌，验证不能归还其他预留的信用。
    // NOLINTNEXTLINE(bugprone-use-after-move)
    directory.Release(std::move(lease));
    EXPECT_EQ(
        std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, now)), ReserveFailure::kCapacity
    );
    directory.Release(std::move(std::get<NodeLease>(second)));
    directory.Release(std::move(std::get<NodeLease>(third)));
    auto available = directory.ReserveNode(Selection(Descriptor()), 1, now);
    ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
    directory.Release(std::move(std::get<NodeLease>(available)));
}

TEST(WorkerReleaseDirectory, EveryReportAllocationFailurePreservesSnapshotRoutesAndCredit)
{
    bool reachedSuccess = false;
    for (std::ptrdiff_t allocation = 0; allocation < 1024; ++allocation) {
        SCOPED_TRACE(allocation);
        NodeDirectory directory(std::chrono::seconds(10));
        const NodeServiceTimePoint now{};
        const NodeSessionIdentity node{"127.0.0.1:1", "node"};
        ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 1, now).result.accepted);
        auto original = Report(node, {Descriptor()});
        original.instances.front().advertisement.maxLiveSessions = 1;
        ASSERT_TRUE(Apply(directory, original, now).accepted);
        auto held = directory.ReserveNode(Selection(Descriptor()), 1, now);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
        const auto before = directory.CaptureSnapshot();
        auto updated = Descriptor();
        updated.contract.release.version = "2.0";
        const auto replacement = Report(node, {updated});
        bool failed = false;
        bool accepted = false;
        try {
            allocation_failure::Scope failOnce(allocation);
            accepted = Apply(directory, replacement, now).accepted;
        } catch (const std::bad_alloc&) {
            failed = true;
        }
        if (!failed) {
            ASSERT_TRUE(accepted);
            directory.Release(std::move(std::get<NodeLease>(held)));
            reachedSuccess = true;
            break;
        }
        const auto after = directory.CaptureSnapshot();
        ASSERT_EQ(after.size(), before.size());
        EXPECT_EQ(after.front().sequence, before.front().sequence);
        EXPECT_EQ(after.front().Instances(), original.instances);
        const auto frozen = directory.FreezeReleases(now);
        ASSERT_NE(frozen->find(updated.contract.release.pluginId), frozen->end());
        EXPECT_EQ(frozen->at(updated.contract.release.pluginId).version, "1.0");
        EXPECT_EQ(
            std::get<ReserveFailure>(directory.ReserveNode(Selection(Descriptor()), 1, now)), ReserveFailure::kCapacity
        );
        EXPECT_EQ(
            std::get<ReserveFailure>(directory.ReserveNode(Selection(updated), 1, now)), ReserveFailure::kNotFound
        );
        directory.Release(std::move(std::get<NodeLease>(held)));
        ASSERT_TRUE(Apply(directory, replacement, now).accepted);
        auto available = directory.ReserveNode(Selection(updated), 1, now);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
        directory.Release(std::move(std::get<NodeLease>(available)));
    }
    EXPECT_TRUE(reachedSuccess);
}

TEST(WorkerReleaseDirectory, MultiReleaseReportAllocationFailuresKeepSharedSnapshotAndCredit)
{
    bool reachedSuccess = false;
    for (std::ptrdiff_t allocation = 0; allocation < 1024; ++allocation) {
        SCOPED_TRACE(allocation);
        NodeDirectory directory(std::chrono::seconds(10));
        const NodeServiceTimePoint now{};
        const NodeSessionIdentity node{"127.0.0.1:1", "node"};
        ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 1, now).result.accepted);
        const auto first = Descriptor();
        auto second = first;
        second.contract.release.version = "2.0";
        auto third = first;
        third.contract.release.version = "3.0";
        const auto original = Report(node, {first, first, second});
        ASSERT_TRUE(Apply(directory, original, now).accepted);
        const auto before = directory.CaptureSnapshot();
        const auto frozen = directory.FreezeReleases(now);
        auto held = directory.ReserveNode(Selection(first), 1, now);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(held));
        const auto replacement = Report(node, {first, first, second, third});
        bool failed = false;
        bool accepted = false;
        try {
            allocation_failure::Scope failOnce(allocation);
            accepted = Apply(directory, replacement, now).accepted;
        } catch (const std::bad_alloc&) {
            failed = true;
        }
        if (!failed) {
            ASSERT_TRUE(accepted);
            EXPECT_EQ(directory.FreezeReleases(now)->at(first.contract.release.pluginId), third.contract.release);
            directory.Release(std::move(std::get<NodeLease>(held)));
            reachedSuccess = true;
            break;
        }
        const auto after = directory.CaptureSnapshot();
        ASSERT_EQ(after.size(), 1U);
        EXPECT_EQ(after.front().sequence, before.front().sequence);
        EXPECT_EQ(after.front().instanceSnapshot, before.front().instanceSnapshot);
        EXPECT_EQ(after.front().Instances(), original.instances);
        EXPECT_EQ(directory.FreezeReleases(now), frozen);
        EXPECT_EQ(std::get<ReserveFailure>(directory.ReserveNode(Selection(first), 1, now)), ReserveFailure::kCapacity);
        EXPECT_EQ(
            std::get<ReserveFailure>(directory.ReserveNode(Selection(second), 1, now)), ReserveFailure::kCapacity
        );
        EXPECT_EQ(std::get<ReserveFailure>(directory.ReserveNode(Selection(third), 1, now)), ReserveFailure::kNotFound);
        directory.Release(std::move(std::get<NodeLease>(held)));
        ASSERT_TRUE(Apply(directory, replacement, now).accepted);
        EXPECT_EQ(directory.FreezeReleases(now)->at(first.contract.release.pluginId), third.contract.release);
        auto available = directory.ReserveNode(Selection(third), 1, now);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
        directory.Release(std::move(std::get<NodeLease>(available)));
    }
    EXPECT_TRUE(reachedSuccess);
}

TEST(WorkerReleaseDirectory, EveryRegistrationAllocationFailureKeepsPreviousSessionAndRoutes)
{
    bool reachedSuccess = false;
    for (std::ptrdiff_t allocation = 0; allocation < 1024; ++allocation) {
        SCOPED_TRACE(allocation);
        NodeDirectory directory(std::chrono::seconds(10));
        const NodeServiceTimePoint now{};
        const NodeSessionIdentity node{"127.0.0.1:1", "old-node"};
        ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 1, now).result.accepted);
        const auto report = Report(node, {Descriptor()});
        ASSERT_TRUE(Apply(directory, report, now).accepted);
        const auto before = directory.CaptureSnapshot();
        bool failed = false;
        bool accepted = false;
        try {
            allocation_failure::Scope failOnce(allocation);
            accepted = directory.RegisterNode(node.endpoint, "new-node", 1, now).result.accepted;
        } catch (const std::bad_alloc&) {
            failed = true;
        }
        if (!failed) {
            ASSERT_TRUE(accepted);
            reachedSuccess = true;
            break;
        }
        const auto after = directory.CaptureSnapshot();
        ASSERT_EQ(after.size(), before.size());
        EXPECT_EQ(after.front().session, node);
        EXPECT_EQ(after.front().sequence, before.front().sequence);
        EXPECT_EQ(after.front().Instances(), report.instances);
        EXPECT_TRUE(directory.IsCurrent(node, now));
        auto available = directory.ReserveNode(Selection(Descriptor()), 1, now);
        ASSERT_TRUE(std::holds_alternative<NodeLease>(available));
        directory.Release(std::move(std::get<NodeLease>(available)));
        ASSERT_TRUE(directory.RegisterNode(node.endpoint, "new-node", 1, now).result.accepted);
        EXPECT_TRUE(directory.IsCurrent({node.endpoint, "new-node"}, now));
    }
    EXPECT_TRUE(reachedSuccess);
}

TEST(WorkerReleaseDirectory, EveryExpiryAllocationFailureKeepsAllSessionsUntilNotificationsArePrepared)
{
    bool reachedSuccess = false;
    for (std::ptrdiff_t allocation = 0; allocation < 1024; ++allocation) {
        SCOPED_TRACE(allocation);
        NodeDirectory directory(std::chrono::milliseconds(10));
        const NodeServiceTimePoint now{};
        for (const auto& node :
             {NodeSessionIdentity{"127.0.0.1:1", "node-one"}, NodeSessionIdentity{"127.0.0.1:2", "node-two"}}) {
            ASSERT_TRUE(directory.RegisterNode(node.endpoint, node.instanceId, 1, now).result.accepted);
            ASSERT_TRUE(Apply(directory, Report(node, {Descriptor()}), now).accepted);
        }
        const auto before = directory.CaptureSnapshot();
        const auto expired = now + std::chrono::milliseconds(11);
        bool failed = false;
        std::vector<NodeSessionIdentity> removed;
        try {
            allocation_failure::Scope failOnce(allocation);
            removed = directory.ExpireSessions(expired);
        } catch (const std::bad_alloc&) {
            failed = true;
        }
        if (!failed) {
            EXPECT_EQ(removed.size(), 2U);
            EXPECT_EQ(directory.NodeCount(), 0U);
            reachedSuccess = true;
            break;
        }
        const auto after = directory.CaptureSnapshot();
        EXPECT_EQ(after.size(), 2U);
        EXPECT_EQ(after.front().sequence, before.front().sequence);
        EXPECT_EQ(directory.NodeCount(), 2U);
        EXPECT_EQ(directory.ExpireSessions(expired).size(), 2U);
        EXPECT_EQ(directory.NodeCount(), 0U);
    }
    EXPECT_TRUE(reachedSuccess);
}
}  // namespace
}  // namespace dcp

namespace dcp {
namespace {
TEST(WorkerReleaseDirectory, RootOutputSelectionUsesCapabilitiesDefaultAndRejectsUnsupportedEncoding)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity session{"127.0.0.1:1", "outputs-worker"};
    auto descriptor = Descriptor();
    descriptor.contract.operations = {
        {"calculate",
         PayloadEncoding::kJson,
         PayloadEncoding::kBinary,
         {PayloadEncoding::kBinary, PayloadEncoding::kJson}}
    };
    ASSERT_TRUE(directory.RegisterNode(session.endpoint, session.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(session, {descriptor}), now).accepted);
    RootSelectionInput input{descriptor.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096};
    auto selected = directory.PrepareRoot(input, now);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(selected));
    EXPECT_EQ(std::get<RootSelection>(selected).selectedOutputEncoding, PayloadEncoding::kBinary);
    input.requestedOutputEncoding = PayloadEncoding::kBinary;
    selected = directory.PrepareRoot(input, now);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(selected));
    EXPECT_EQ(std::get<RootSelection>(selected).selectedOutputEncoding, PayloadEncoding::kBinary);
    input.requestedOutputEncoding = PayloadEncoding::kJson;
    selected = directory.PrepareRoot(input, now);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(selected));
    EXPECT_EQ(std::get<RootSelection>(selected).selectedOutputEncoding, PayloadEncoding::kJson);
    input.requestedOutputEncoding = PayloadEncoding::kProtobuf;
    EXPECT_EQ(
        std::get<RootSelectionFailure>(directory.PrepareRoot(input, now)), RootSelectionFailure::kOutputNotAcceptable
    );
}
}  // namespace
}  // namespace dcp

namespace dcp {
namespace {
TEST(WorkerReleaseDirectory, OutputSelectionNeverFallsBackToAnOlderSupportingRelease)
{
    NodeDirectory directory(std::chrono::seconds(10));
    const NodeServiceTimePoint now{};
    const NodeSessionIdentity lowerSession{"127.0.0.1:1", "lower-output-worker"};
    const NodeSessionIdentity higherSession{"127.0.0.1:2", "higher-output-worker"};
    auto lower = Descriptor();
    lower.contract.release.version = "1.0";
    lower.contract.operations = {{"calculate", PayloadEncoding::kJson, PayloadEncoding::kBinary}};
    auto higher = lower;
    higher.contract.release.version = "2.0";
    higher.contract.operations = {{"calculate", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    ASSERT_TRUE(directory.RegisterNode(lowerSession.endpoint, lowerSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(directory.RegisterNode(higherSession.endpoint, higherSession.instanceId, 1, now).result.accepted);
    ASSERT_TRUE(Apply(directory, Report(lowerSession, {lower}), now).accepted);
    ASSERT_TRUE(Apply(directory, Report(higherSession, {higher}), now).accepted);
    RootSelectionInput input{lower.contract.release.pluginId, PayloadEncoding::kJson, 1, 4096};
    auto selected = directory.PrepareRoot(input, now);
    ASSERT_TRUE(std::holds_alternative<RootSelection>(selected));
    EXPECT_EQ(std::get<RootSelection>(selected).selection.release.version, "2.0");
    EXPECT_EQ(std::get<RootSelection>(selected).selectedOutputEncoding, PayloadEncoding::kJson);
    input.requestedOutputEncoding = PayloadEncoding::kBinary;
    EXPECT_EQ(
        std::get<RootSelectionFailure>(directory.PrepareRoot(input, now)), RootSelectionFailure::kOutputNotAcceptable
    );
}
}  // namespace
}  // namespace dcp

#include <atomic>
#include <condition_variable>
#include <limits>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "infra/memory/MemoryBudget.h"

namespace dcp::memory {
namespace {
TEST(MemoryBudgetTest, NormalAdmissionLeavesProtectedCapacityForCriticalTransfers)
{
    MemoryBudget budget(64, 16);
    auto normal = budget.TryAcquire(48);
    if (!normal.has_value()) {
        FAIL() << "普通内存租约申请失败";
    }
    EXPECT_FALSE(budget.TryAcquire(1));
    auto critical = budget.TryAcquire(16, MemoryPriority::kCritical);
    if (!critical.has_value()) {
        FAIL() << "关键传输内存租约申请失败";
    }
    EXPECT_FALSE(budget.TryAcquire(1, MemoryPriority::kCritical));
    const auto full = budget.Snapshot();
    EXPECT_EQ(full.limit, 64U);
    EXPECT_EQ(full.protectedBytes, 16U);
    EXPECT_EQ(full.usedBytes, 64U);
    EXPECT_EQ(full.normalBytes, 48U);
    EXPECT_EQ(full.peakBytes, 64U);
    EXPECT_EQ(full.rejectedRequests, 2U);
    normal.reset();
    critical.reset();
    EXPECT_EQ(budget.Snapshot().usedBytes, 0U);
    EXPECT_EQ(budget.Snapshot().normalBytes, 0U);
    EXPECT_EQ(budget.Snapshot().peakBytes, 64U);
}

TEST(MemoryBudgetTest, ResizeFailureKeepsOwnershipAndBothCountersUnchanged)
{
    MemoryBudget budget(64, 16);
    auto normal = budget.TryAcquire(48);
    auto critical = budget.TryAcquire(16, MemoryPriority::kCritical);
    if (!normal.has_value()) {
        FAIL() << "普通内存租约申请失败";
    }
    if (!critical.has_value()) {
        FAIL() << "关键传输内存租约申请失败";
    }
    EXPECT_FALSE(normal.value().Resize(49));
    EXPECT_EQ(normal.value().Size(), 48U);
    EXPECT_EQ(budget.Snapshot().usedBytes, 64U);
    EXPECT_EQ(budget.Snapshot().normalBytes, 48U);
    ASSERT_TRUE(normal.value().Resize(32));
    ASSERT_TRUE(critical.value().Resize(32));
    EXPECT_FALSE(normal.value().Resize(48));
    EXPECT_EQ(normal.value().Size(), 32U);
    EXPECT_EQ(budget.Snapshot().usedBytes, 64U);
    EXPECT_EQ(budget.Snapshot().normalBytes, 32U);
    ASSERT_TRUE(critical.value().Resize(0));
    ASSERT_TRUE(normal.value().Resize(48));
    EXPECT_EQ(budget.Snapshot().usedBytes, 48U);
    EXPECT_FALSE(normal.value().Resize(std::numeric_limits<std::size_t>::max()));
    EXPECT_EQ(normal.value().Size(), 48U);
}

TEST(MemoryBudgetTest, SplitMergeAndMovesTransferOwnershipWithoutDoubleCharging)
{
    MemoryBudget budget(100);
    auto acquired = budget.TryAcquire(40);
    if (!acquired.has_value()) {
        FAIL() << "基础内存租约申请失败";
    }
    auto owner = std::move(acquired.value());
    EXPECT_FALSE(acquired.value());
    auto part = owner.Split(15);
    EXPECT_EQ(owner.Size(), 25U);
    EXPECT_EQ(part.Size(), 15U);
    EXPECT_EQ(budget.Snapshot().usedBytes, 40U);
    EXPECT_THROW(owner.Split(26), std::invalid_argument);
    EXPECT_EQ(owner.Size(), 25U);
    ASSERT_TRUE(part.Resize(20));
    ASSERT_TRUE(owner.Merge(std::move(part)));
    // Merge 成功必须将来源变为空租约；显式验证合法的移后查询接口。
    EXPECT_FALSE(part);  // NOLINT(bugprone-use-after-move)
    EXPECT_EQ(owner.Size(), 45U);
    EXPECT_EQ(budget.Snapshot().usedBytes, 45U);
    auto destination = budget.TryAcquire(10);
    if (!destination.has_value()) {
        FAIL() << "移动目标内存租约申请失败";
    }
    destination.value() = std::move(owner);
    // 移动赋值必须清空来源；bool 转换是 MemoryLease 明确支持的移后接口。
    EXPECT_FALSE(owner);  // NOLINT(bugprone-use-after-move)
    EXPECT_EQ(destination.value().Size(), 45U);
    EXPECT_EQ(budget.Snapshot().usedBytes, 45U);
    EXPECT_TRUE(destination.value().Merge(std::move(destination.value())));
    EXPECT_TRUE(destination.value());
    EXPECT_EQ(destination.value().Size(), 45U);
    destination.reset();
    EXPECT_EQ(budget.Snapshot().usedBytes, 0U);
}

TEST(MemoryBudgetTest, IncompatibleMergesPreserveBothLeases)
{
    MemoryBudget first(100, 20);
    MemoryBudget second(100);
    auto normal = first.TryAcquire(20);
    auto critical = first.TryAcquire(10, MemoryPriority::kCritical);
    auto foreign = second.TryAcquire(15);
    if (!normal.has_value()) {
        FAIL() << "普通内存租约申请失败";
    }
    if (!critical.has_value()) {
        FAIL() << "关键传输内存租约申请失败";
    }
    if (!foreign.has_value()) {
        FAIL() << "另一预算的内存租约申请失败";
    }
    EXPECT_FALSE(normal.value().Merge(std::move(critical.value())));
    EXPECT_FALSE(normal.value().Merge(std::move(foreign.value())));
    EXPECT_EQ(normal.value().Size(), 20U);
    EXPECT_EQ(critical.value().Size(), 10U);
    EXPECT_EQ(foreign.value().Size(), 15U);
    EXPECT_EQ(first.Snapshot().usedBytes, 30U);
    EXPECT_EQ(second.Snapshot().usedBytes, 15U);
    MemoryLease empty;
    ASSERT_TRUE(empty.Merge(std::move(normal.value())));
    EXPECT_EQ(empty.Size(), 20U);
    EXPECT_FALSE(normal.value());
    MemoryLease anotherEmpty;
    EXPECT_TRUE(empty.Merge(std::move(anotherEmpty)));
    EXPECT_EQ(empty.Size(), 20U);
}

TEST(MemoryBudgetTest, LeasesRemainValidAfterBudgetOwnerIsDestroyed)
{
    auto budget = std::make_unique<MemoryBudget>(100);
    auto lease = budget->TryAcquire(80);
    if (!lease.has_value()) {
        FAIL() << "内存租约申请失败";
    }
    budget.reset();
    EXPECT_TRUE(lease.value().Resize(100));
    EXPECT_FALSE(lease.value().Resize(101));
    auto part = lease.value().Split(40);
    EXPECT_EQ(lease.value().Size(), 60U);
    EXPECT_TRUE(lease.value().Merge(std::move(part)));
    EXPECT_EQ(lease.value().Size(), 100U);
    lease.value().Reset();
    EXPECT_FALSE(lease.value());
    EXPECT_TRUE(lease.value().Resize(0));
    EXPECT_FALSE(lease.value().Resize(1));
}

TEST(MemoryBudgetTest, ConfigurationAndZeroByteLeasesKeepFiniteBoundaries)
{
    EXPECT_THROW(MemoryBudget(0), std::invalid_argument);
    EXPECT_THROW(MemoryBudget(10, 11), std::invalid_argument);
    MemoryBudget protectedOnly(10, 10);
    EXPECT_FALSE(protectedOnly.TryAcquire(1));
    auto zero = protectedOnly.TryAcquire(0);
    if (!zero.has_value()) {
        FAIL() << "零字节内存租约申请失败";
    }
    EXPECT_EQ(zero.value().Size(), 0U);
    EXPECT_TRUE(zero.value());
    EXPECT_FALSE(zero.value().Resize(1));
    EXPECT_TRUE(protectedOnly.TryAcquire(10, MemoryPriority::kCritical));
    EXPECT_EQ(protectedOnly.Snapshot().usedBytes, 0U);
}

TEST(MemoryBudgetTest, ConcurrentDistinctOwnersNeverExceedTheSharedProcessLimit)
{
    MemoryBudget budget(64, 16);
    std::mutex mutex;
    std::condition_variable changed;
    std::size_t ready = 0;
    bool start = false;
    std::atomic<bool> invalidSnapshot{false};
    std::vector<std::thread> workers;
    for (std::size_t worker = 0; worker < 8; ++worker) {
        workers.emplace_back([&, worker] {
            {
                std::unique_lock<std::mutex> lock(mutex);
                ++ready;
                changed.notify_all();
                changed.wait(lock, [&] { return start; });
            }
            const auto priority = worker % 3 == 0 ? MemoryPriority::kCritical : MemoryPriority::kNormal;
            for (std::size_t iteration = 0; iteration < 1000; ++iteration) {
                auto lease = budget.TryAcquire(1 + (worker + iteration) % 8, priority);
                if (lease && iteration % 2 == 0) {
                    auto part = lease->Split(lease->Size() / 2);
                    if (!lease->Merge(std::move(part))) {
                        invalidSnapshot = true;
                    }
                }
                const auto snapshot = budget.Snapshot();
                if (snapshot.usedBytes > 64 || snapshot.normalBytes > 48 || snapshot.normalBytes > snapshot.usedBytes ||
                    snapshot.peakBytes > 64) {
                    invalidSnapshot = true;
                }
            }
        });
    }
    {
        std::unique_lock<std::mutex> lock(mutex);
        changed.wait(lock, [&] { return ready == workers.size(); });
        start = true;
        changed.notify_all();
    }
    for (auto& worker : workers) {
        worker.join();
    }
    EXPECT_FALSE(invalidSnapshot);
    EXPECT_EQ(budget.Snapshot().usedBytes, 0U);
    EXPECT_EQ(budget.Snapshot().normalBytes, 0U);
}

TEST(MemoryBudgetTest, MaximumLogicalBudgetChecksGrowthWithoutUnsignedWraparound)
{
    const auto maximum = std::numeric_limits<std::size_t>::max();
    MemoryBudget budget(maximum, 1);
    auto normal = budget.TryAcquire(maximum - 1);
    auto critical = budget.TryAcquire(1, MemoryPriority::kCritical);
    if (!normal.has_value()) {
        FAIL() << "最大边界的普通内存租约申请失败";
    }
    if (!critical.has_value()) {
        FAIL() << "最大边界的关键传输内存租约申请失败";
    }
    EXPECT_EQ(budget.Snapshot().usedBytes, maximum);
    EXPECT_FALSE(normal.value().Resize(maximum));
    EXPECT_FALSE(critical.value().Resize(2));
    EXPECT_EQ(budget.Snapshot().usedBytes, maximum);
    ASSERT_TRUE(normal.value().Resize(0));
    ASSERT_TRUE(critical.value().Resize(maximum));
    EXPECT_EQ(budget.Snapshot().usedBytes, maximum);
    critical.reset();
    EXPECT_EQ(budget.Snapshot().usedBytes, 0U);
}
}  // namespace
}  // namespace dcp::memory

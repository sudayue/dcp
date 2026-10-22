/** @brief 有界等待、容量事件派发及真实尾部排空行为。 */
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <new>
#include <stdexcept>
#include <thread>
#include <utility>

#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "infra/memory/MemoryBudget.h"
#include "job/JobExecutor.h"
#include "support/ExecutionResultTestSupport.h"
#include "support/NativeTaskTestSupport.h"

namespace allocation_failure {
std::atomic<std::size_t> bytes{0};
std::atomic<bool> triggered{false};
class Scope final
{
public:
    explicit Scope(std::size_t size)
    {
        triggered = false;
        bytes = size;
    }
    ~Scope() { bytes = 0; }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
};
}  // namespace allocation_failure

// 唯一尺寸的一次真实 new 失败，可跨执行队列线程命中升温分配，不给生产代码加入测试端口。
[[gnu::noinline]] void* operator new(std::size_t size)
{
    auto expected = size;
    if (size != 0 && allocation_failure::bytes.compare_exchange_strong(expected, 0)) {
        allocation_failure::triggered = true;
        throw std::bad_alloc();
    }
    if (auto* pointer = std::malloc(size == 0 ? 1 : size)) {
        return pointer;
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
[[gnu::noinline]] void operator delete(void* pointer) noexcept
{
    // 此处与上方 malloc 配对；分析器已把 delete 表达式计作释放，会将本次 free 重复建模。
    std::free(pointer);  // NOLINT(clang-analyzer-cplusplus.NewDelete)
}
[[gnu::noinline]] void operator delete[](void* pointer) noexcept
{
    std::free(pointer);
}
[[gnu::noinline]] void operator delete(void* pointer, std::size_t) noexcept
{
    std::free(pointer);
}
[[gnu::noinline]] void operator delete[](void* pointer, std::size_t) noexcept
{
    std::free(pointer);
}
[[gnu::noinline]] void operator delete(void* pointer, const std::nothrow_t&) noexcept
{
    ::operator delete(pointer);
}
[[gnu::noinline]] void operator delete[](void* pointer, const std::nothrow_t&) noexcept
{
    ::operator delete[](pointer);
}

namespace dcp {
namespace {
using execution_contract::ExecutionCode;
using namespace std::chrono_literals;

struct Pending
{
    std::promise<TaskDone> started;
    JobExecutor::TaskStart Start()
    {
        return [this](TaskDone done) {
            started.set_value(std::move(done));
            return true;
        };
    }
    TaskDone Wait() { return started.get_future().get(); }
};
auto IgnoreResult()
{
    return [](TaskOutcome) {};
}
auto Succeed()
{
    return [](TaskDone done) {
        done(test::DeliverTaskResult(test::Succeeded("{}", "完成")));
        return true;
    };
}
void Finish(TaskDone& done)
{
    auto completion = std::exchange(done, {});
    completion(test::DeliverTaskResult(test::Succeeded("{}", "完成")));
}

TEST(JobExecutorTest, DeferredTasksRetainBoundedInputAndCloseCancelsThem)
{
    JobExecutorOptions options;
    options.queueCapacity = 2;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    std::promise<void> attempted;
    std::atomic<int> attempts{0};
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        {[&](TaskDone) {
             if (++attempts == 1) {
                 attempted.set_value();
             }
             return false;
         },
         IgnoreResult(), [&] { ++cancelled; }, 600}
    ));
    attempted.get_future().wait();
    ASSERT_TRUE(executor.TrySubmit({[](TaskDone) { return false; }, IgnoreResult(), [&] { ++cancelled; }, 400}));
    EXPECT_FALSE(executor.TrySubmit({Succeed(), IgnoreResult(), [] {}, 1}));
    EXPECT_FALSE(executor.TrySubmit({Succeed(), IgnoreResult(), [] {}, std::numeric_limits<std::size_t>::max()}));
    EXPECT_EQ(executor.QueuedTaskCount(), 2U);
    EXPECT_EQ(executor.QueuedPayloadSize(), 1000U);
    executor.Stop();
    EXPECT_EQ(cancelled.load(), 2);
    EXPECT_EQ(executor.QueuedTaskCount(), 0U);
    EXPECT_EQ(executor.QueuedPayloadSize(), 0U);
    EXPECT_FALSE(executor.TrySubmit({Succeed(), IgnoreResult(), [] {}, 0}));
}

TEST(JobExecutorTest, ColdQueueSpillsSmallInputsAndPrefetchDoesNotBorrowProtectedMemory)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-job-heat-" + GenerateUuidV4());
    storage::FileStoreOptions files;
    files.directory = directory;
    files.minFreeSize = 0;
    auto store = std::make_shared<storage::FileStore>(files);
    auto budget = std::make_shared<memory::MemoryBudget>(4096, 2048);
    JobExecutorOptions options;
    options.memoryBudget = budget;
    options.payloadStore = store;
    options.prefetchCount = 0;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    auto lease = budget->TryAcquire(128);
    if (!lease.has_value()) {
        FAIL() << "测试正文预留失败";
    }
    auto input = std::make_shared<payload::Payload>(std::string(100, 'q'), std::move(lease.value()));
    std::promise<void> attempted;
    ASSERT_TRUE(executor.TrySubmit(
        {[&](TaskDone) {
             EXPECT_FALSE(input->IsMemory());
             EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
             attempted.set_value();
             return false;
         },
         IgnoreResult(), [] {}, 100, "cold", input}
    ));
    ASSERT_EQ(attempted.get_future().wait_for(2s), std::future_status::ready);
    executor.Stop();
    ASSERT_FALSE(input->MakeHot(budget));
    EXPECT_EQ(input->MemoryBytes(), std::string(100, 'q'));
    input.reset();
    store.reset();
    std::filesystem::remove_all(directory);
}

TEST(JobExecutorTest, PrefetchAllocationFailureKeepsColdBodyAndContinuesDispatchAndStop)
{
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-job-prefetch-" + GenerateUuidV4());
    storage::FileStoreOptions files;
    files.directory = directory;
    files.minFreeSize = 0;
    auto store = std::make_shared<storage::FileStore>(files);
    constexpr std::size_t kInputSize = 173123;
    auto input = std::make_shared<payload::Payload>(std::string(kInputSize, 'p'));
    ASSERT_FALSE(input->Spill(*store));
    ASSERT_FALSE(input->IsMemory());
    auto budget = std::make_shared<memory::MemoryBudget>(kInputSize * 2);
    JobExecutorOptions options;
    options.memoryBudget = budget;
    options.payloadStore = store;
    options.prefetchCount = 1;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    std::promise<void> dispatched;
    auto completion = dispatched.get_future();
    allocation_failure::Scope failure(kInputSize + 1);
    ASSERT_TRUE(executor.TrySubmit(
        {[&](TaskDone done) {
             EXPECT_TRUE(allocation_failure::triggered.load());
             EXPECT_FALSE(input->IsMemory());
             EXPECT_EQ(input->ByteSize(), kInputSize);
             EXPECT_EQ(budget->Snapshot().usedBytes, 0U);
             char byte = 0;
             std::size_t read = 0;
             std::string error;
             EXPECT_TRUE(input->Read(kInputSize - 1, &byte, 1, read, error));
             EXPECT_EQ(read, 1U);
             EXPECT_EQ(byte, 'p');
             done(test::DeliverTaskResult(test::Succeeded("{}", "冷文件直接派发")));
             dispatched.set_value();
             return true;
         },
         IgnoreResult(), [] {}, kInputSize, "prefetch-failure", input}
    ));
    ASSERT_EQ(completion.wait_for(2s), std::future_status::ready);
    executor.Stop();
    EXPECT_EQ(executor.InflightTaskCount(), 0U);
    EXPECT_EQ(executor.QueuedTaskCount(), 0U);
    input.reset();
    store.reset();
    std::filesystem::remove_all(directory);
}

TEST(JobExecutorTest, BusyTargetDoesNotBlockOtherTargetsAndDoesNotSpin)
{
    JobExecutorOptions options;
    options.queueCapacity = 4;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    std::atomic<int> attempts{0};
    ASSERT_TRUE(executor.TrySubmit(
        {[&](TaskDone) {
             ++attempts;
             return false;
         },
         IgnoreResult(), [] {}, 600}
    ));
    Pending ready;
    ASSERT_TRUE(executor.TrySubmit({ready.Start(), IgnoreResult(), [] {}, 100}));
    auto done = ready.Wait();
    // started 在 start 回调内发布；派发器须等回调返回后才扣除该项排队正文。
    const auto dispatchDeadline = std::chrono::steady_clock::now() + 2s;
    while (executor.QueuedPayloadSize() != 600U && std::chrono::steady_clock::now() < dispatchDeadline) {
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_EQ(executor.QueuedPayloadSize(), 600U);
    // 事件到达可多扫描一轮；没有后续容量事件时，待调度项不能持续重试。
    std::this_thread::sleep_for(20ms);
    const auto stable = attempts.load();
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(attempts.load(), stable);
    EXPECT_LT(stable, 5);
    Finish(done);
    executor.Stop();
}

TEST(JobExecutorTest, WakeDuringDeferredAttemptIsNotLost)
{
    JobExecutorOptions options;
    options.queueCapacity = 2;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    std::promise<void> attempted;
    std::promise<void> release;
    const auto released = release.get_future().share();
    std::promise<TaskDone> started;
    std::atomic<int> attempts{0};
    ASSERT_TRUE(executor.TrySubmit(
        {[&](TaskDone done) {
             if (++attempts == 1) {
                 attempted.set_value();
                 released.wait();
                 return false;
             }
             started.set_value(std::move(done));
             return true;
         },
         IgnoreResult(), [] {}, 600}
    ));
    attempted.get_future().wait();
    EXPECT_EQ(executor.QueuedPayloadSize(), 600U);
    executor.Wake();
    release.set_value();
    auto result = started.get_future();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    auto done = result.get();
    EXPECT_EQ(attempts.load(), 2);
    Finish(done);
    executor.Stop();
}

TEST(JobExecutorTest, CancellingDeferredJobReleasesInputWithoutWaitingForRunningJob)
{
    JobExecutorOptions options;
    options.queueCapacity = 4;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    Pending running;
    ASSERT_TRUE(executor.TrySubmit({running.Start(), IgnoreResult(), [] {}, 0, "running"}));
    auto done = running.Wait();
    auto input = std::make_shared<int>(42);
    const std::weak_ptr<int> retained = input;
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        {[input](TaskDone) { return false; }, IgnoreResult(), [&] { ++cancelled; }, 600, "cancelled"}
    ));
    input.reset();
    ASSERT_FALSE(retained.expired());
    EXPECT_TRUE(executor.Cancel("cancelled"));
    // 若正处于短暂尝试中，取消在返回时完成；Stop 同样必须等这个尾部。
    executor.Close();
    Finish(done);
    executor.Stop();
    EXPECT_EQ(executor.QueuedPayloadSize(), 0U);
    EXPECT_EQ(cancelled.load(), 1);
    EXPECT_TRUE(retained.expired());
    EXPECT_FALSE(executor.Cancel("cancelled"));
    EXPECT_FALSE(executor.Cancel("running"));
}

TEST(JobExecutorTest, CancellationDuringAttemptDoesNotRequeueDeferredInput)
{
    JobExecutorOptions options;
    options.queueCapacity = 1;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    std::promise<void> attempted;
    std::promise<void> release;
    const auto released = release.get_future().share();
    std::promise<void> cancelled;
    std::atomic<int> attempts{0};
    ASSERT_TRUE(executor.TrySubmit(
        {[&](TaskDone) {
             ++attempts;
             attempted.set_value();
             released.wait();
             return false;
         },
         IgnoreResult(), [&] { cancelled.set_value(); }, 600, "pending"}
    ));
    attempted.get_future().wait();
    EXPECT_TRUE(executor.Cancel("pending"));
    executor.Wake();
    release.set_value();
    cancelled.get_future().wait();
    executor.Stop();
    EXPECT_EQ(executor.QueuedTaskCount(), 0U);
    EXPECT_EQ(executor.QueuedPayloadSize(), 0U);
    EXPECT_EQ(attempts.load(), 1);
}

TEST(JobExecutorTest, StopTracksCompletionTailWithoutRestrictingOtherTasks)
{
    JobExecutorOptions options;
    options.queueCapacity = 2;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    Pending first;
    Pending second;
    std::promise<void> entered;
    std::promise<void> release;
    const auto released = release.get_future().share();
    auto capture = std::make_shared<int>(42);
    const std::weak_ptr<int> retained = capture;
    ASSERT_TRUE(executor.TrySubmit(
        {[start = first.Start(), capture](TaskDone done) { return start(std::move(done)); },
         [&, capture](TaskOutcome) {
             entered.set_value();
             released.wait();
         },
         [capture] {}, 0}
    ));
    auto firstDone = first.Wait();
    capture.reset();
    std::thread completing([&] { Finish(firstDone); });
    entered.get_future().wait();
    ASSERT_TRUE(executor.TrySubmit({second.Start(), IgnoreResult(), [] {}, 0}));
    auto secondDone = second.Wait();
    EXPECT_FALSE(retained.expired());
    EXPECT_EQ(executor.InflightTaskCount(), 2U);
    Finish(secondDone);
    auto stopped = std::async(std::launch::async, [&] { executor.Stop(); });
    EXPECT_EQ(stopped.wait_for(20ms), std::future_status::timeout);
    release.set_value();
    completing.join();
    stopped.get();
    EXPECT_TRUE(retained.expired());
    EXPECT_EQ(executor.InflightTaskCount(), 0U);
}

TEST(JobExecutorTest, CloseWaitsForAttemptBeforeDeclaringDrain)
{
    JobExecutorOptions options;
    options.queueCapacity = 1;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    std::promise<void> attempted;
    std::promise<void> release;
    const auto released = release.get_future().share();
    std::atomic<int> cancelled{0};
    ASSERT_TRUE(executor.TrySubmit(
        {[&](TaskDone) {
             attempted.set_value();
             released.wait();
             return false;
         },
         IgnoreResult(), [&] { ++cancelled; }, 600}
    ));
    attempted.get_future().wait();
    auto stopped = std::async(std::launch::async, [&] { executor.Stop(); });
    EXPECT_EQ(stopped.wait_for(20ms), std::future_status::timeout);
    release.set_value();
    stopped.get();
    EXPECT_EQ(cancelled.load(), 1);
    EXPECT_EQ(executor.QueuedPayloadSize(), 0U);
}

TEST(JobExecutorTest, ExceptionsConvergeAndExecutorCanRestart)
{
    JobExecutorOptions options;
    options.queueCapacity = 2;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    std::promise<ExecutionCode> failed;
    ASSERT_TRUE(executor.TrySubmit(
        {[](TaskDone) -> bool { throw std::runtime_error("模拟发起异常"); },
         [&](TaskOutcome result) {
             failed.set_value(result.Code());
             throw std::runtime_error("模拟终态异常");
         },
         [] {}, 0}
    ));
    EXPECT_EQ(failed.get_future().get(), ExecutionCode::kInternal);
    executor.Stop();
    ASSERT_TRUE(executor.Start());
    std::promise<void> completed;
    ASSERT_TRUE(executor.TrySubmit({Succeed(), [&](TaskOutcome) { completed.set_value(); }, [] {}, 0}));
    completed.get_future().wait();
    executor.Stop();
}

TEST(JobExecutorTest, InlineCompletionDoesNotLoseWakeupsOrRecurse)
{
    JobExecutorOptions options;
    options.queueCapacity = 1024;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    constexpr int kCount = 1000;
    std::atomic<int> completed{0};
    std::promise<void> allDone;
    for (int index = 0; index < kCount; ++index) {
        ASSERT_TRUE(executor.TrySubmit(
            {Succeed(),
             [&](TaskOutcome) {
                 if (++completed == kCount) {
                     allDone.set_value();
                 }
             },
             [] {}, 0}
        ));
    }
    auto result = allDone.get_future();
    EXPECT_EQ(result.wait_for(5s), std::future_status::ready);
    executor.Stop();
    EXPECT_EQ(completed.load(), kCount);
    EXPECT_EQ(executor.InflightTaskCount(), 0U);
}

TEST(JobExecutorTest, RejectsInvalidCapacityAndCallbacks)
{
    JobExecutorOptions zeroQueueOptions;
    zeroQueueOptions.queueCapacity = 0;
    zeroQueueOptions.queueMaxPayloadSize = 1;
    JobExecutor zeroQueue(zeroQueueOptions);
    JobExecutorOptions zeroBytesOptions;
    zeroBytesOptions.queueCapacity = 1;
    zeroBytesOptions.queueMaxPayloadSize = 0;
    JobExecutor zeroBytes(zeroBytesOptions);
    EXPECT_FALSE(zeroQueue.Start());
    EXPECT_FALSE(zeroBytes.Start());
    JobExecutor executor;
    ASSERT_TRUE(executor.Start());
    EXPECT_FALSE(executor.TrySubmit({{}, IgnoreResult(), [] {}, 0}));
    EXPECT_FALSE(executor.TrySubmit({Succeed(), {}, [] {}, 0}));
    EXPECT_FALSE(executor.TrySubmit({Succeed(), IgnoreResult(), {}, 0}));
}

TEST(JobExecutorTest, ConcurrentDuplicateCallbacksDeliverCompletionOnce)
{
    JobExecutorOptions options;
    options.queueCapacity = 2;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    Pending pending;
    std::atomic<int> count{0};
    ASSERT_TRUE(executor.TrySubmit({pending.Start(), [&](TaskOutcome) { ++count; }, [] {}, 0}));
    auto done = pending.Wait();
    std::thread first([done] { done(test::DeliverTaskResult(test::Succeeded("first"))); });
    std::thread second([done] { done(test::DeliverTaskResult(test::Succeeded("second"))); });
    first.join();
    second.join();
    done = {};
    executor.Stop();
    EXPECT_EQ(count.load(), 1);
    EXPECT_EQ(executor.InflightTaskCount(), 0U);
}

TEST(JobExecutorTest, ExceptionAfterInlineCompletionDoesNotDeliverSecondCompletion)
{
    JobExecutorOptions options;
    options.queueCapacity = 2;
    options.queueMaxPayloadSize = 1000;
    JobExecutor executor(options);
    ASSERT_TRUE(executor.Start());
    std::atomic<int> count{0};
    std::promise<void> completed;
    ASSERT_TRUE(executor.TrySubmit(
        {[](TaskDone done) -> bool {
             done(test::DeliverTaskResult(test::Succeeded("bytes")));
             throw std::runtime_error("完成后发起函数异常");
         },
         [&](TaskOutcome) {
             ++count;
             completed.set_value();
         },
         [] {}, 0}
    ));
    completed.get_future().wait();
    executor.Stop();
    EXPECT_EQ(count.load(), 1);
}
}  // namespace
}  // namespace dcp

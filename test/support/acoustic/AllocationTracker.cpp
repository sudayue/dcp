
#include "AllocationTracker.h"

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <new>

#ifdef DCP_ACOUSTIC_TEST_THREAD_LAUNCH
#include <utility>

#include <dlfcn.h>
#include <pthread.h>
#endif

extern "C" {
void* __real_malloc(std::size_t size) noexcept;
void __real_free(void* address) noexcept;
void* __real_calloc(std::size_t count, std::size_t size) noexcept;
void* __real_realloc(void* address, std::size_t size) noexcept;
int __real_posix_memalign(void** address, std::size_t alignment, std::size_t size) noexcept;
void* __real_aligned_alloc(std::size_t alignment, std::size_t size) noexcept;
}

namespace {
using dcp::acoustic::test_support::AllocationStats;
constexpr std::size_t kSlotCount = 32768;
enum class SlotState : unsigned char
{
    kEmpty,
    kOccupied,
    kDeleted
};
struct Slot
{
    void* address = nullptr;
    std::size_t size = 0;
    SlotState state = SlotState::kEmpty;
};
std::array<Slot, kSlotCount> g_slots{};
std::atomic_flag g_lock = ATOMIC_FLAG_INIT;
std::atomic<bool> g_active{false};
std::size_t g_epoch = 0;
AllocationStats g_stats;
#ifdef DCP_ACOUSTIC_TEST_THREAD_LAUNCH
thread_local dcp::acoustic::test_support::ThreadLaunchFailureScope* g_threadLaunchScope = nullptr;
#endif

// 锁内仅操作固定表和标量；不得在这里记录日志、抛异常或创建其他 C++ 对象。
class Guard final
{
public:
    Guard() noexcept
    {
        while (g_lock.test_and_set(std::memory_order_acquire)) {
        }
    }
    ~Guard() { g_lock.clear(std::memory_order_release); }
    Guard(const Guard&) = delete;
    Guard& operator=(const Guard&) = delete;
};

void Increment(std::size_t& value) noexcept
{
    if (value == std::numeric_limits<std::size_t>::max()) {
        g_stats.complete = false;
    } else {
        ++value;
    }
}

std::size_t Hash(void* address) noexcept
{
    auto bits = reinterpret_cast<std::uintptr_t>(address) >> 4U;
    bits ^= bits >> 16U;
    return bits % kSlotCount;
}

Slot* Find(void* address) noexcept
{
    const auto first = Hash(address);
    for (std::size_t offset = 0; offset < kSlotCount; ++offset) {
        auto& slot = g_slots[(first + offset) % kSlotCount];
        if (slot.state == SlotState::kEmpty) {
            return nullptr;
        }
        if (slot.state == SlotState::kOccupied && slot.address == address) {
            return &slot;
        }
    }
    return nullptr;
}

void Remove(void* address) noexcept
{
    if (!address) {
        return;
    }
    auto* slot = Find(address);
    if (!slot) {
        return;
    }
    if (slot->size > g_stats.currentBytes || g_stats.currentAllocations == 0) {
        g_stats.complete = false;
        g_stats.currentBytes = 0;
        g_stats.currentAllocations = 0;
    } else {
        g_stats.currentBytes -= slot->size;
        --g_stats.currentAllocations;
    }
    slot->state = SlotState::kDeleted;
    slot->address = nullptr;
    slot->size = 0;
}

void Add(void* address, std::size_t size, bool cppAllocation) noexcept
{
    if (!address) {
        if (size != 0) {
            Increment(g_stats.failedAllocationCount);
        }
        return;
    }
    Increment(g_stats.allocationCount);
    if (cppAllocation) {
        Increment(g_stats.cppAllocationCount);
    } else {
        Increment(g_stats.cAllocationCount);
    }
    const auto first = Hash(address);
    Slot* available = nullptr;
    for (std::size_t offset = 0; offset < kSlotCount; ++offset) {
        auto& slot = g_slots[(first + offset) % kSlotCount];
        if (slot.state == SlotState::kOccupied && slot.address == address) {
            g_stats.complete = false;
            return;
        }
        if (slot.state != SlotState::kOccupied && !available) {
            available = &slot;
        }
        if (slot.state == SlotState::kEmpty) {
            break;
        }
    }
    if (!available) {
        g_stats.complete = false;
        return;
    }
    *available = {address, size, SlotState::kOccupied};
    Increment(g_stats.currentAllocations);
    if (size > std::numeric_limits<std::size_t>::max() - g_stats.currentBytes) {
        g_stats.complete = false;
    } else {
        g_stats.currentBytes += size;
    }
    if (g_stats.currentBytes > g_stats.peakBytes) {
        g_stats.peakBytes = g_stats.currentBytes;
    }
    if (g_stats.currentAllocations > g_stats.peakAllocations) {
        g_stats.peakAllocations = g_stats.currentAllocations;
    }
}

void Record(void* address, std::size_t size, bool cppAllocation) noexcept
{
    if (!g_active.load(std::memory_order_acquire)) {
        return;
    }
    const Guard guard;
    if (g_active.load(std::memory_order_relaxed)) {
        Add(address, size, cppAllocation);
    }
}

void RecordFailure() noexcept
{
    if (!g_active.load(std::memory_order_acquire)) {
        return;
    }
    const Guard guard;
    if (g_active.load(std::memory_order_relaxed)) {
        Increment(g_stats.failedAllocationCount);
    }
}

void* AllocateCpp(std::size_t size, std::size_t alignment)
{
    // 使用 real 入口避免同一次 new 被 malloc wrapper 再次计数，不在用户区添加记录器头。
    for (;;) {
        void* address = nullptr;
        const auto requested = size == 0 ? 1 : size;
        if (alignment <= alignof(std::max_align_t)) {
            address = __real_malloc(requested);
        } else if (__real_posix_memalign(&address, alignment, requested) != 0) {
            address = nullptr;
        }
        if (address) {
            Record(address, size, true);
            return address;
        }
        RecordFailure();
        const auto handler = std::get_new_handler();
        if (!handler) {
            throw std::bad_alloc{};
        }
        handler();
    }
}
}  // namespace

namespace dcp::acoustic::test_support {
AllocationScope::AllocationScope() noexcept
{
    const Guard guard;
    if (g_active.load(std::memory_order_relaxed)) {
        return;
    }
    g_slots.fill(Slot{});
    g_stats = AllocationStats{};
    ++g_epoch;
    if (g_epoch == 0) {
        ++g_epoch;
    }
    m_epoch = g_epoch;
    g_active.store(true, std::memory_order_release);
}

AllocationScope::~AllocationScope()
{
    const Guard guard;
    if (m_epoch != 0 && m_epoch == g_epoch) {
        g_active.store(false, std::memory_order_release);
    }
}

AllocationStats AllocationScope::Stats() const noexcept
{
    const Guard guard;
    if (m_epoch == 0 || m_epoch != g_epoch || !g_active.load(std::memory_order_relaxed)) {
        AllocationStats incomplete;
        incomplete.complete = false;
        return incomplete;
    }
    return g_stats;
}
#ifdef DCP_ACOUSTIC_TEST_THREAD_LAUNCH
ThreadLaunchFailureScope::ThreadLaunchFailureScope(std::size_t failOnAttempt, std::function<void()> beforeFailure)
    : m_failOnAttempt(failOnAttempt)
    , m_beforeFailure(std::move(beforeFailure))
    , m_previous(g_threadLaunchScope)
{
    g_threadLaunchScope = this;
}

ThreadLaunchFailureScope::~ThreadLaunchFailureScope()
{
    g_threadLaunchScope = m_previous;
}

int ThreadLaunchError()
{
    if (!g_threadLaunchScope) {
        return 0;
    }
    auto& scope = *g_threadLaunchScope;
    if (++scope.m_attempts != scope.m_failOnAttempt) {
        return 0;
    }
    if (scope.m_beforeFailure) {
        scope.m_beforeFailure();
    }
    return EAGAIN;
}
#endif
}  // namespace dcp::acoustic::test_support

extern "C" {
void* __wrap_malloc(std::size_t size) noexcept
{
    auto* address = __real_malloc(size);
    Record(address, size, false);
    return address;
}

void __wrap_free(void* address) noexcept
{
    if (address && g_active.load(std::memory_order_acquire)) {
        const Guard guard;
        if (g_active.load(std::memory_order_relaxed)) {
            Remove(address);
        }
    }
    __real_free(address);
}

void* __wrap_calloc(std::size_t count, std::size_t size) noexcept
{
    if (size != 0 && count > std::numeric_limits<std::size_t>::max() / size) {
        errno = ENOMEM;
        RecordFailure();
        return nullptr;
    }
    auto* address = __real_calloc(count, size);
    Record(address, count * size, false);
    return address;
}

void* __wrap_realloc(void* previous, std::size_t size) noexcept
{
    if (!g_active.load(std::memory_order_acquire)) {
        return __real_realloc(previous, size);
    }
    // realloc 可能释放旧地址并让另一线程立即复用；真实调用与表替换必须在同一锁内完成。
    const Guard guard;
    auto* address = __real_realloc(previous, size);
    if (g_active.load(std::memory_order_relaxed)) {
        if (address || size == 0) {
            Remove(previous);
            Add(address, size, false);
        } else {
            Increment(g_stats.failedAllocationCount);
        }
    }
    return address;
}

int __wrap_posix_memalign(void** output, std::size_t alignment, std::size_t size) noexcept
{
    const auto error = __real_posix_memalign(output, alignment, size);
    if (error == 0) {
        Record(*output, size, false);
    } else {
        RecordFailure();
    }
    return error;
}

void* __wrap_aligned_alloc(std::size_t alignment, std::size_t size) noexcept
{
    auto* address = __real_aligned_alloc(alignment, size);
    Record(address, size, false);
    return address;
}
}  // extern "C"

void* operator new(std::size_t size)
{
    return AllocateCpp(size, alignof(std::max_align_t));
}
void* operator new[](std::size_t size)
{
    return ::operator new(size);
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    try {
        return ::operator new(size);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t size, const std::nothrow_t& tag) noexcept
{
    return ::operator new(size, tag);
}
void* operator new(std::size_t size, std::align_val_t alignment)
{
    return AllocateCpp(size, static_cast<std::size_t>(alignment));
}
void* operator new[](std::size_t size, std::align_val_t alignment)
{
    return ::operator new(size, alignment);
}
void* operator new(std::size_t size, std::align_val_t alignment, const std::nothrow_t&) noexcept
{
    try {
        return ::operator new(size, alignment);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t size, std::align_val_t alignment, const std::nothrow_t& tag) noexcept
{
    return ::operator new(size, alignment, tag);
}

void operator delete(void* address) noexcept
{
    __wrap_free(address);
}
void operator delete[](void* address) noexcept
{
    __wrap_free(address);
}
void operator delete(void* address, std::size_t) noexcept
{
    __wrap_free(address);
}
void operator delete[](void* address, std::size_t) noexcept
{
    __wrap_free(address);
}
void operator delete(void* address, std::align_val_t) noexcept
{
    __wrap_free(address);
}
void operator delete[](void* address, std::align_val_t) noexcept
{
    __wrap_free(address);
}
void operator delete(void* address, std::size_t, std::align_val_t) noexcept
{
    __wrap_free(address);
}
void operator delete[](void* address, std::size_t, std::align_val_t) noexcept
{
    __wrap_free(address);
}
void operator delete(void* address, const std::nothrow_t&) noexcept
{
    __wrap_free(address);
}
void operator delete[](void* address, const std::nothrow_t&) noexcept
{
    __wrap_free(address);
}
void operator delete(void* address, std::align_val_t, const std::nothrow_t&) noexcept
{
    __wrap_free(address);
}
void operator delete[](void* address, std::align_val_t, const std::nothrow_t&) noexcept
{
    __wrap_free(address);
}

#ifdef DCP_ACOUSTIC_TEST_THREAD_LAUNCH
// std::thread 的启动发生在共享 libstdc++ 内；可执行文件符号插入才能覆盖这个真实调用边界。
// RTLD_NEXT 仍经过已装载的 Sanitizer 拦截器；本定义只编入 solver 测试，不影响合同测试或生产目标。
extern "C" int pthread_create(
    pthread_t* thread, const pthread_attr_t* attributes, void* (*entry)(void*), void* argument
) noexcept
{
    if (const auto error = dcp::acoustic::test_support::ThreadLaunchError()) {
        return error;
    }
    using CreateThread = int (*)(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
    static const auto create = reinterpret_cast<CreateThread>(dlsym(RTLD_NEXT, "pthread_create"));
    if (!create) {
        return ENOSYS;
    }
    return create(thread, attributes, entry, argument);
}
#endif

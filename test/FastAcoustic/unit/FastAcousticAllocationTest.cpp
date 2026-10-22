#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <new>

#include <gtest/gtest.h>

#include "ThreadPool.h"
#include "bhc_interface.h"

namespace fastaf_allocation_failure {
thread_local bool enabled = false;
thread_local std::ptrdiff_t remaining = -1;
thread_local std::array<void*, 128> allocations{};

class Scope final
{
public:
    explicit Scope(std::ptrdiff_t count) noexcept
    {
        remaining = count;
        enabled = true;
    }
    ~Scope()
    {
        enabled = false;
        remaining = -1;
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;
    static std::size_t LiveAllocations()
    {
        return std::count_if(allocations.begin(), allocations.end(), [](const void* memory) {
            return memory != nullptr;
        });
    }
};
}  // namespace fastaf_allocation_failure

// 仅显式 Scope 的当前线程注入并追踪 C++ new；Eigen 内部 malloc 不属于此探针的覆盖范围。
[[gnu::noinline]] void* operator new(std::size_t size)
{
    namespace probe = fastaf_allocation_failure;
    if (probe::enabled && probe::remaining == 0) {
        probe::remaining = -1;
        throw std::bad_alloc();
    }
    if (probe::enabled && probe::remaining > 0) {
        --probe::remaining;
    }
    auto* memory = std::malloc(size == 0 ? 1 : size);
    if (!memory) {
        throw std::bad_alloc();
    }
    if (probe::enabled) {
        const auto available = std::find(probe::allocations.begin(), probe::allocations.end(), nullptr);
        if (available == probe::allocations.end()) {
            std::free(memory);
            throw std::bad_alloc();
        }
        *available = memory;
    }
    return memory;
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
    auto& allocations = fastaf_allocation_failure::allocations;
    const auto found = std::find(allocations.begin(), allocations.end(), memory);
    if (found != allocations.end()) {
        *found = nullptr;
    }
    std::free(memory);
}
[[gnu::noinline]] void operator delete[](void* memory) noexcept
{
    ::operator delete(memory);
}
[[gnu::noinline]] void operator delete(void* memory, std::size_t) noexcept
{
    ::operator delete(memory);
}
[[gnu::noinline]] void operator delete[](void* memory, std::size_t) noexcept
{
    ::operator delete(memory);
}
[[gnu::noinline]] void operator delete(void* memory, const std::nothrow_t&) noexcept
{
    ::operator delete(memory);
}
[[gnu::noinline]] void operator delete[](void* memory, const std::nothrow_t&) noexcept
{
    ::operator delete(memory);
}

namespace {
TEST(PreparedFieldFastAcoustic, ConstructorAllocationFailuresReleaseAllPreviouslyOwnedObjects)
{
    ThreadPool pool(1);
    for (const bool withPool : {false, true}) {
        SCOPED_TRACE(withPool);
        bool constructed = false;
        std::size_t failures = 0;
        for (std::ptrdiff_t failureIndex = 0; failureIndex < 64; ++failureIndex) {
            SCOPED_TRACE(failureIndex);
            bool failed = false;
            std::size_t liveAllocations = 0;
            {
                fastaf_allocation_failure::Scope probe(failureIndex);
                try {
                    if (withPool) {
                        const bhc_interface interface(pool);
                    } else {
                        const bhc_interface interface;
                    }
                } catch (const std::bad_alloc&) {
                    failed = true;
                }
                liveAllocations = probe.LiveAllocations();
            }
            ASSERT_EQ(liveAllocations, 0U) << "构造失败不能留下已分配的原核对象";
            if (!failed) {
                constructed = true;
                break;
            }
            ++failures;
        }
        EXPECT_TRUE(constructed);
        // PIMPL、parameters、output 和七个子对象的每个 new 都须实际失败一次。
        EXPECT_GE(failures, 10U);
    }
}

}  // namespace

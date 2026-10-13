#ifndef DCP_TEST_SUPPORT_ACOUSTIC_ALLOCATION_TRACKER_H
#define DCP_TEST_SUPPORT_ACOUSTIC_ALLOCATION_TRACKER_H

#include <cstddef>

#ifdef DCP_ACOUSTIC_TEST_THREAD_LAUNCH
#include <functional>
#endif

namespace dcp::acoustic::test_support {
/** @brief 当前测试计量周期的分配器请求字节；不含分配器元数据、线程栈或操作系统 RSS。 */
struct AllocationStats
{
    std::size_t allocationCount = 0;
    std::size_t currentSize = 0; ///< 单位：字节。
    std::size_t peakSize = 0; ///< 单位：字节。
    std::size_t currentAllocations = 0;
    std::size_t peakAllocations = 0;
    std::size_t cAllocationCount = 0;
    std::size_t cppAllocationCount = 0;
    std::size_t failedAllocationCount = 0;
    /** @brief 嵌套周期、记录空间不足或计数溢出时为 false，不得将不完整计量用于容量通过结论。 */
    bool complete = true;
};

/** @brief 仅供测试的全进程分配计量周期，记录器本身不分配堆内存。
 * @note 每次构造清空统计；只统计周期内创建的对象，已有 GTest/JSON 对象不计入。
 * 同时只允许一个周期，工作线程可并发分配；开始/结束时须已排空上一周期的工作线程。
 * 比较 currentSize 是否归零前须先释放输入与结果。测试断言、日志也应在取得快照之后执行。
 * 链接 AllocationTracker.cpp 时必须提供 --wrap=malloc/free/calloc/realloc/posix_memalign/aligned_alloc。
 * 全局 new/delete 由该实现提供；可观察静态链接数值代码与头内 Eigen 调用，不拦截共享库内部自调用。
 * GCC TSan 可直接链接；Clang TSan 使用 -shared-libsan，避免静态 runtime 的同名强符号冲突。
 * Eigen 自己申请的对齐预留计入 malloc payload；计量不是全程序未初始化或泄漏检测的替代。
 */
class AllocationScope final
{
public:
    AllocationScope() noexcept;
    ~AllocationScope();
    AllocationScope(const AllocationScope&) = delete;
    AllocationScope& operator=(const AllocationScope&) = delete;
    AllocationScope(AllocationScope&&) = delete;
    AllocationScope& operator=(AllocationScope&&) = delete;
    /** @brief 无分配地取得一致快照；无效或已被替代的周期返回 complete=false。 */
    AllocationStats Stats() const noexcept;

private:
    std::size_t m_epoch = 0;
};
#ifdef DCP_ACOUSTIC_TEST_THREAD_LAUNCH
/** @brief 仅求解测试拦截本线程发起的 pthread_create；指定第几次返回 EAGAIN，零表示只计数。
 * @note 回调在拒绝启动前运行，必须不抛异常；已启动线程须在周期结束前加入。
 * 同一线程可嵌套周期，结束后恢复外层计数与注入规则。
 */
class ThreadLaunchFailureScope final
{
public:
    explicit ThreadLaunchFailureScope(std::size_t failOnAttempt, std::function<void()> beforeFailure = {});
    ~ThreadLaunchFailureScope();
    ThreadLaunchFailureScope(const ThreadLaunchFailureScope&) = delete;
    ThreadLaunchFailureScope& operator=(const ThreadLaunchFailureScope&) = delete;
    ThreadLaunchFailureScope(ThreadLaunchFailureScope&&) = delete;
    ThreadLaunchFailureScope& operator=(ThreadLaunchFailureScope&&) = delete;
    std::size_t Attempts() const noexcept { return m_attempts; }

private:
    friend int ThreadLaunchError();
    std::size_t m_failOnAttempt;
    std::size_t m_attempts = 0;
    std::function<void()> m_beforeFailure;
    ThreadLaunchFailureScope* m_previous;
};
#endif
}  // namespace dcp::acoustic::test_support

#endif  // DCP_TEST_SUPPORT_ACOUSTIC_ALLOCATION_TRACKER_H

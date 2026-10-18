/** @brief 测试失败路径的栈上收尾责任；必须先释放受控门闩，再等待真实资源尾部。 */
#ifndef DCP_TEST_SUPPORT_SCOPE_EXIT_H
#define DCP_TEST_SUPPORT_SCOPE_EXIT_H

#include <cstdlib>
#include <utility>

#include <gtest/gtest.h>

namespace dcp::test {
/** @brief 未排空的测试资源仍可能借用栈对象，禁止失败后继续析构这些对象。 */
inline void RequireTestDrain(bool drained, const char* resource)
{
    if (!drained) {
        ADD_FAILURE() << resource << " 未在测试期限内排空，终止测试进程以保留原失败并避免悬空借用";
        std::abort();
    }
}

template <typename TCleanup>
class ScopeExit final
{
public:
    explicit ScopeExit(TCleanup cleanup)
        : m_cleanup(std::move(cleanup))
    {
    }
    ~ScopeExit() { Run(); }
    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;
    ScopeExit(ScopeExit&&) = delete;
    ScopeExit& operator=(ScopeExit&&) = delete;

    /** @brief 允许正常路径提前收尾；异常或致命断言仍由析构领取同一责任。 */
    void Run() noexcept
    {
        if (!m_active) {
            return;
        }
        m_active = false;
        try {
            m_cleanup();
        } catch (...) {
            ADD_FAILURE() << "测试资源收尾异常，不能继续销毁被异步借用的对象";
            std::abort();
        }
    }

private:
    TCleanup m_cleanup;
    bool m_active = true;
};
}  // namespace dcp::test

#endif  // DCP_TEST_SUPPORT_SCOPE_EXIT_H

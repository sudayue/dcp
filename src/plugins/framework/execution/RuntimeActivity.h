/** @file RuntimeActivity.h
 * @brief 实例内 Compute 与 Workflow 共享的实际业务执行容量。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ACTIVITY_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ACTIVITY_H

#include <cstddef>
#include <functional>
#include <memory>

namespace dcp::plugin {

/** @brief Runtime 内部同步边界；公开头不传播 bthread 类型。 */
class RuntimeActivity final
{
    struct State;

public:
    /** @brief 独占一份活动信用；移动转移归还责任，空租约表示未取得信用。
     * 只保活容量账本，不拥有运行时；析构或 Reset 后才允许等待者使用同一信用。
     */
    class Lease final
    {
    public:
        Lease() noexcept = default;
        ~Lease();
        Lease(Lease&&) noexcept = default;
        Lease& operator=(Lease&& other) noexcept;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;
        explicit operator bool() const noexcept;
        /** @brief 归还所持信用；空租约和重复归还不改变账本，不调用外部代码。 */
        void Reset() noexcept;

    private:
        friend class RuntimeActivity;
        explicit Lease(std::shared_ptr<State> state) noexcept;
        std::shared_ptr<State> m_state;
    };

    explicit RuntimeActivity(std::size_t capacity);
    ~RuntimeActivity();
    RuntimeActivity(const RuntimeActivity&) = delete;
    RuntimeActivity& operator=(const RuntimeActivity&) = delete;

    /** @brief 可在 std::thread/bthread 等待；停止时返回空租约。
     * 停止查询在容量锁外执行，查询异常向调用者传播且不取得信用。
     */
    Lease Acquire(const std::function<bool()>& stopRequested);
    std::size_t Active() const;
    /** @brief 冻结的实际执行容量，供运行机制装配核对。 */
    std::size_t Capacity() const noexcept;

private:
    std::shared_ptr<State> m_state;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ACTIVITY_H

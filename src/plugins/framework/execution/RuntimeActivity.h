/** @file RuntimeActivity.h
 * @brief 插件运行时代次内唯一的本地业务容量；清理通道使用独立的有界容量。
 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ACTIVITY_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ACTIVITY_H

#include <cstddef>
#include <functional>
#include <memory>

namespace dcp::plugin {

/** @brief 原生业务线程的本地同步边界；公开头不传播具体同步类型。 */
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
        /** @brief 归还所持信用并在锁外通知；空租约和重复归还不改变账本。 */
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

    /** @brief 在原生业务线程等待；停止时返回空租约，不在 RPC 调度线程等待计算额度。
     * 停止查询在容量锁外执行，查询异常向调用者传播且不取得信用。
     */
    Lease Acquire(const std::function<bool()>& stopRequested);
    /** @brief 不等待地领取额度；唯一 FIFO 调度器使用本入口。 */
    Lease TryAcquire();
    /** @brief 安装本代容量归还通知；通知在门禁锁外执行，不能拥有运行时。 */
    void SetReleased(std::function<void()> notify);
    std::size_t Active() const;
    /** @brief 冻结的实际执行容量，供运行机制装配核对。 */
    std::size_t Capacity() const noexcept;

private:
    std::shared_ptr<State> m_state;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ACTIVITY_H

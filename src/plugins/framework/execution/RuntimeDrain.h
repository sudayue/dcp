/** @brief 插件运行机制的请求尾部排空；独立于业务状态与准入额度。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_DRAIN_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_DRAIN_H

#include <chrono>
#include <memory>

namespace dcp::plugin {

class RuntimeDrain final
{
    struct State;

public:
    /** @brief 声明在请求资源之前，最后析构；覆盖完成捕获和最终退出报告。
     * 租约只保活排空状态，不反向拥有运行时；移动后原租约不再参与排空。
     */
    class Lease final
    {
    public:
        ~Lease();
        Lease(Lease&&) noexcept = default;
        Lease& operator=(Lease&&) = delete;
        Lease(const Lease&) = delete;
        Lease& operator=(const Lease&) = delete;

    private:
        friend class RuntimeDrain;
        explicit Lease(std::shared_ptr<State> state);
        std::shared_ptr<State> m_state;
    };

    RuntimeDrain();
    RuntimeDrain(const RuntimeDrain&) = delete;
    RuntimeDrain& operator=(const RuntimeDrain&) = delete;
    /** @brief 接管一个请求的真实尾部；接纳与停止规则仍由所属运行时维护。 */
    Lease Acquire();
    /** @brief 在首次停止的绝对期限内等待全部租约释放；期限已过仍复核当前排空事实。 */
    bool WaitUntil(std::chrono::steady_clock::time_point deadline) const;

private:
    std::shared_ptr<State> m_state;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_DRAIN_H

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
public:
    explicit RuntimeActivity(std::size_t capacity);
    ~RuntimeActivity();
    RuntimeActivity(const RuntimeActivity&) = delete;
    RuntimeActivity& operator=(const RuntimeActivity&) = delete;

    /** @brief 可在 std::thread/bthread 等待；停止时不取得容量并返回 false。 */
    bool Enter(const std::function<bool()>& stopRequested);
    void Leave();
    std::size_t Active() const;
    /** @brief 冻结的实际执行容量，供运行机制装配核对。 */
    std::size_t Capacity() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_RUNTIME_ACTIVITY_H

/** @brief Worker 任务准入与排空业务状态 */
#ifndef DCP_PLATFORM_EXECUTION_EXECUTION_ADMISSION_H
#define DCP_PLATFORM_EXECUTION_EXECUTION_ADMISSION_H
#include <cstddef>

#include "ExecutionTypes.h"

namespace dcp {
/** @brief 单代执行服务的任务准入与排空规则，不拥有请求、锁或等待机制。
 * 调用方须串行化状态和计数的访问；构造后固定的 Capacity() 可独立读取。
 * 成功领取的名额须保留至请求真实尾部，并由调用方恰好归还一次。
 * Stopped 为本代终态；本对象计数排空不代表调用方的其他资源已排空。
 */
class ExecutionAdmission
{
public:
    /** @brief 建立 Created 状态且尚无在途名额的准入规则。
     * @param maxTasks 最大同时持有名额数，必须大于零。
     * @throws std::invalid_argument maxTasks 为零。
     */
    explicit ExecutionAdmission(std::size_t maxTasks);
    /** @brief Created 转为 Running；已在 Running 时幂等返回 true，Stopping/Stopped 时返回 false。 */
    bool Start();
    /** @brief 仅在 Running 且容量未满时领取一个名额；失败返回 false 且不改变计数。 */
    bool TryAcquire();
    /** @brief 归还一个成功领取的名额，停止期间仍可归还；计数已为零时无操作。
     * 调用方负责与成功的 TryAcquire() 一一配对，本方法不检测重复归还。
     */
    void Release();
    /** @brief 除 Stopped 外均转为 Stopping，立即拒绝后续准入；不取消请求或等待排空。 */
    void BeginStop();
    /** @brief 仅在 Stopping 且计数为零时转为 Stopped；其他情况无操作，不执行等待。 */
    void FinishStop();
    /** @brief 返回是否没有尚未归还的名额；与生命周期独立，Created/Running 时也可能为 true。 */
    bool IsDrained() const;
    /** @brief 返回本代准入状态，不推导调用方其他资源的生命周期。 */
    NodeExecutionState State() const;
    /** @brief 返回成功领取且尚未归还的名额数。 */
    std::size_t ActiveCount() const;
    /** @brief 返回构造时固定的最大同时持有名额数。 */
    std::size_t Capacity() const;

private:
    std::size_t m_capacity;
    std::size_t m_active = 0;
    NodeExecutionState m_state = NodeExecutionState::kCreated;
};
}  // namespace dcp
#endif

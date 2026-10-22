#ifndef DCP_INFRA_MEMORY_MEMORY_BUDGET_H
#define DCP_INFRA_MEMORY_MEMORY_BUDGET_H

#include <cstddef>
#include <memory>
#include <optional>

namespace dcp::memory {
/** @brief 正式程序在加载算法或启动服务前核对实际 cgroup v2 硬边界；不可兑现时抛出异常。 */
void VerifyProcessMemoryBoundary(std::size_t hardLimit);
enum class MemoryPriority
{
    kNormal,
    kCritical
};
struct MemorySnapshot
{
    std::size_t limit = 0;
    std::size_t protectedBytes = 0;
    std::size_t usedBytes = 0;
    std::size_t normalBytes = 0;
    std::size_t peakBytes = 0;
    std::size_t rejectedRequests = 0;
};
class MemoryBudget;
/** @brief 可转交的内存预留；正文必须先于租约释放，不表示进程 RSS。
 * 同一租约由其拥有者串行操作；不同租约可并发操作同一账本。
 */
class MemoryLease final
{
public:
    MemoryLease() = default;
    MemoryLease(MemoryLease&& other) noexcept;
    MemoryLease& operator=(MemoryLease&& other) noexcept;
    ~MemoryLease();
    MemoryLease(const MemoryLease&) = delete;
    MemoryLease& operator=(const MemoryLease&) = delete;
    std::size_t Size() const noexcept { return m_bytes; }
    explicit operator bool() const noexcept { return static_cast<bool>(m_state); }
    /** @brief 增长失败保持原值；缩减前调用者已释放对应正文。 */
    bool Resize(std::size_t bytes);
    /** @brief 转出部分预留，不改变总计费；超额时抛出 invalid_argument。 */
    MemoryLease Split(std::size_t bytes);
    /** @brief 合并同预算同优先级预留；不兼容时双方保持不变。 */
    bool Merge(MemoryLease&& other);
    void Reset() noexcept;

private:
    friend class MemoryBudget;
    struct State;
    MemoryLease(std::shared_ptr<State> state, std::size_t bytes, MemoryPriority priority);
    std::shared_ptr<State> m_state;
    std::size_t m_bytes = 0;
    MemoryPriority m_priority = MemoryPriority::kNormal;
};
/** @brief 进程受管预算；保底供运行、恢复和必要传输使用，所有租约共用一个同步边界。 */
class MemoryBudget final
{
public:
    explicit MemoryBudget(std::size_t limit, std::size_t protectedBytes = 0);
    MemoryBudget(const MemoryBudget&) = delete;
    MemoryBudget& operator=(const MemoryBudget&) = delete;
    std::optional<MemoryLease> TryAcquire(std::size_t bytes, MemoryPriority priority = MemoryPriority::kNormal);
    MemorySnapshot Snapshot() const;
    std::size_t Limit() const noexcept;
    /** @brief 复核交接租约属于本进程账本；零字节租约仍有明确归属。 */
    bool Owns(const MemoryLease& lease) const noexcept;

private:
    std::shared_ptr<MemoryLease::State> m_state;
};
}  // namespace dcp::memory
#endif  // DCP_INFRA_MEMORY_MEMORY_BUDGET_H

/** @brief 由运行时所有者同步归还的 Worker 容量预留 */
#ifndef DCP_PLATFORM_RUNTIME_NODE__WORKER_RESERVATION_H
#define DCP_PLATFORM_RUNTIME_NODE__WORKER_RESERVATION_H
#include <memory>
#include <variant>

#include "core/node/WorkerDirectory.h"

namespace dcp {
struct WorkerDirectoryOwner;

/**
 * @brief 一次 Worker 调度容量预留
 *
 * move-only 对象析构时精确释放其持有的旧实例 slot；Worker 替换不会改变释放目标。
 */
class WorkerReservation
{
public:
    WorkerReservation(WorkerReservation&& other) noexcept;
    WorkerReservation& operator=(WorkerReservation&& other) noexcept;
    ~WorkerReservation() noexcept;

    WorkerReservation(const WorkerReservation&) = delete;
    WorkerReservation& operator=(const WorkerReservation&) = delete;

    /** @brief 返回本次预留固定的 Worker 调用目标 */
    WorkerDispatchTarget Target() const;

private:
    friend class WorkerService;

    WorkerReservation(std::shared_ptr<WorkerDirectoryOwner> owner, WorkerLease lease) noexcept;
    void Release() noexcept;

    std::shared_ptr<WorkerDirectoryOwner> m_owner;
    WorkerLease m_lease;
};

/** @brief 精确发布的原子预留结果：选中即持有容量槽，析构自动释放。 */
using ReserveResult = std::variant<WorkerReservation, ReserveFailure>;

}  // namespace dcp
#endif

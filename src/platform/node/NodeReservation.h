/** @brief 由运行时所有者同步归还的 Worker 容量预留 */
#ifndef DCP_PLATFORM_NODE_NODE_RESERVATION_H
#define DCP_PLATFORM_NODE_NODE_RESERVATION_H
#include <memory>
#include <variant>

#include "NodeDirectory.h"

namespace dcp {
struct NodeDirectoryOwner;

/**
 * @brief 一次 Worker 调度容量预留
 *
 * move-only 对象析构时精确释放其持有的旧实例 slot；Worker 替换不会改变释放目标。
 */
class NodeReservation
{
public:
    NodeReservation(NodeReservation&& other) noexcept;
    NodeReservation& operator=(NodeReservation&& other) noexcept;
    ~NodeReservation() noexcept;

    NodeReservation(const NodeReservation&) = delete;
    NodeReservation& operator=(const NodeReservation&) = delete;

    /** @brief 返回本次预留固定的 Worker 调用目标 */
    NodeDispatchTarget Target() const;
    /** @brief 返回同一次实例预留冻结的结果字节上限，不再查询目录。 */
    std::size_t MaxResultSize() const noexcept { return m_lease.maxResultSize; }

private:
    friend class NodeService;

    NodeReservation(std::shared_ptr<NodeDirectoryOwner> owner, NodeLease lease) noexcept;
    void Release() noexcept;

    std::shared_ptr<NodeDirectoryOwner> m_owner;
    NodeLease m_lease;
};

/** @brief 精确发布的原子预留结果：选中即持有容量槽，析构自动释放。 */
using ReserveResult = std::variant<NodeReservation, ReserveFailure>;

}  // namespace dcp
#endif

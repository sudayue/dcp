/**
 * @file NodeReservation.cpp
 * @brief Master 进程内 Worker 调度值类型实现
 */

#include "NodeReservation.h"

#include <utility>

#include "NodeDirectoryOwner.h"

namespace dcp {

NodeReservation::NodeReservation(std::shared_ptr<NodeDirectoryOwner> owner, NodeLease lease) noexcept
    : m_owner(std::move(owner))
    , m_lease(std::move(lease))
{
}

NodeReservation::NodeReservation(NodeReservation&& other) noexcept
    : m_owner(std::move(other.m_owner))
    , m_lease(std::move(other.m_lease))
{
}

NodeReservation& NodeReservation::operator=(NodeReservation&& other) noexcept
{
    if (this != &other) {
        Release();
        m_owner = std::move(other.m_owner);
        m_lease = std::move(other.m_lease);
    }
    return *this;
}

NodeReservation::~NodeReservation() noexcept
{
    Release();
}

NodeDispatchTarget NodeReservation::Target() const
{
    return m_lease.Target();
}

void NodeReservation::Release() noexcept
{
    if (m_lease.slot != nullptr) {
        {
            std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
            m_owner->directory.Release(m_lease);
            m_lease.slot.reset();
            m_lease.pluginSlot.reset();
        }
        m_owner->NotifyCapacityChanged();
    }
}

}  // namespace dcp

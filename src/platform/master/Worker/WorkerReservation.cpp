/**
 * @file WorkerReservation.cpp
 * @brief Master 进程内 Worker 调度值类型实现
 */

#include "WorkerReservation.h"

#include <utility>

#include "WorkerDirectoryOwner.h"

namespace dcp {

WorkerReservation::WorkerReservation(std::shared_ptr<WorkerDirectoryOwner> owner, WorkerLease lease) noexcept
    : m_owner(std::move(owner))
    , m_lease(std::move(lease))
{
}

WorkerReservation::WorkerReservation(WorkerReservation&& other) noexcept
    : m_owner(std::move(other.m_owner))
    , m_lease(std::move(other.m_lease))
{
}

WorkerReservation& WorkerReservation::operator=(WorkerReservation&& other) noexcept
{
    if (this != &other) {
        Release();
        m_owner = std::move(other.m_owner);
        m_lease = std::move(other.m_lease);
    }
    return *this;
}

WorkerReservation::~WorkerReservation() noexcept
{
    Release();
}

WorkerDispatchTarget WorkerReservation::Target() const
{
    return m_lease.Target();
}

void WorkerReservation::Release() noexcept
{
    if (m_lease.slot != nullptr) {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        m_owner->directory.Release(m_lease.slot);
        m_lease.slot.reset();
    }
}

}  // namespace dcp

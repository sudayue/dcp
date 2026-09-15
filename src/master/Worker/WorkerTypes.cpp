/**
 * @file WorkerTypes.cpp
 * @brief Master 进程内 Worker 调度值类型实现
 */

#include "WorkerTypes.h"

#include <utility>

#include "WorkerDirectoryOwner.h"

namespace dcp {

WorkerReservation::WorkerReservation(std::shared_ptr<WorkerDirectoryOwner> owner, std::shared_ptr<WorkerSlot> slot,
                                     WorkerDispatchTarget target)
    : m_owner(std::move(owner)), m_slot(std::move(slot)), m_target(std::move(target))
{
}

WorkerReservation::WorkerReservation(WorkerReservation&& other) noexcept
    : m_owner(std::move(other.m_owner)), m_slot(std::move(other.m_slot)), m_target(std::move(other.m_target))
{
}

WorkerReservation& WorkerReservation::operator=(WorkerReservation&& other) noexcept
{
    if (this != &other) {
        Release();
        m_owner = std::move(other.m_owner);
        m_slot = std::move(other.m_slot);
        m_target = std::move(other.m_target);
    }
    return *this;
}

WorkerReservation::~WorkerReservation() noexcept
{
    Release();
}

WorkerDispatchTarget WorkerReservation::Target() const
{
    return m_slot == nullptr ? WorkerDispatchTarget{} : m_target;
}

void WorkerReservation::Release() noexcept
{
    if (m_slot != nullptr) {
        std::lock_guard<bthread::Mutex> lock(m_owner->mutex);
        m_owner->directory.Release(m_slot);
        m_slot.reset();
    }
}

}  // namespace dcp

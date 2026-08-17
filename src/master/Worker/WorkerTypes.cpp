/**
 * @file WorkerTypes.cpp
 * @brief Master 进程内 Worker 调度值类型实现
 */

#include "WorkerTypes.h"

#include <utility>

namespace dcp {

WorkerReservation::WorkerReservation(std::shared_ptr<WorkerSlot> slot) : m_slot(std::move(slot)) {}

WorkerReservation::WorkerReservation(WorkerReservation&& other) noexcept : m_slot(std::move(other.m_slot)) {}

WorkerReservation& WorkerReservation::operator=(WorkerReservation&& other) noexcept
{
    if (this != &other) {
        Release();
        m_slot = std::move(other.m_slot);
    }
    return *this;
}

WorkerReservation::~WorkerReservation() noexcept
{
    Release();
}

WorkerDispatchTarget WorkerReservation::Target() const
{
    return m_slot == nullptr ? WorkerDispatchTarget{} : WorkerDispatchTarget{m_slot->endpoint, m_slot->instanceId};
}

void WorkerReservation::Release() noexcept
{
    if (m_slot != nullptr) {
        m_slot->active.fetch_sub(1, std::memory_order_acq_rel);
        m_slot.reset();
    }
}

}  // namespace dcp

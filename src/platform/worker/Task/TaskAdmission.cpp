#include "TaskAdmission.h"

#include <stdexcept>

namespace dcp {
TaskAdmission::TaskAdmission(std::size_t maxTasks)
    : m_capacity(maxTasks)
{
    if (maxTasks == 0) {
        throw std::invalid_argument("Worker 任务容量必须大于零");
    }
}
bool TaskAdmission::Start()
{
    if (m_state == TaskServiceState::kCreated) {
        m_state = TaskServiceState::kRunning;
    }
    return m_state == TaskServiceState::kRunning;
}

bool TaskAdmission::TryAcquire()
{
    if (m_state != TaskServiceState::kRunning || m_active >= m_capacity) {
        return false;
    }
    ++m_active;
    return true;
}

void TaskAdmission::Release()
{
    if (m_active > 0) {
        --m_active;
    }
}

void TaskAdmission::BeginStop()
{
    if (m_state != TaskServiceState::kStopped) {
        m_state = TaskServiceState::kStopping;
    }
}

void TaskAdmission::FinishStop()
{
    if (m_state == TaskServiceState::kStopping && IsDrained()) {
        m_state = TaskServiceState::kStopped;
    }
}

bool TaskAdmission::IsDrained() const
{
    return m_active == 0;
}

TaskServiceState TaskAdmission::State() const
{
    return m_state;
}

std::size_t TaskAdmission::ActiveCount() const
{
    return m_active;
}

std::size_t TaskAdmission::Capacity() const
{
    return m_capacity;
}
}  // namespace dcp

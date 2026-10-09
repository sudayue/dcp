#include "ExecutionAdmission.h"

#include <stdexcept>

#include "ExecutionTypes.h"

namespace dcp {
ExecutionAdmission::ExecutionAdmission(std::size_t maxTasks)
    : m_capacity(maxTasks)
{
    if (maxTasks == 0) {
        throw std::invalid_argument("Worker 任务容量必须大于零");
    }
}
bool ExecutionAdmission::Start()
{
    if (m_state == NodeExecutionState::kCreated) {
        m_state = NodeExecutionState::kRunning;
    }
    return m_state == NodeExecutionState::kRunning;
}

bool ExecutionAdmission::TryAcquire()
{
    if (m_state != NodeExecutionState::kRunning || m_active >= m_capacity) {
        return false;
    }
    ++m_active;
    return true;
}

void ExecutionAdmission::Release()
{
    if (m_active > 0) {
        --m_active;
    }
}

void ExecutionAdmission::BeginStop()
{
    if (m_state != NodeExecutionState::kStopped) {
        m_state = NodeExecutionState::kStopping;
    }
}

void ExecutionAdmission::FinishStop()
{
    if (m_state == NodeExecutionState::kStopping && IsDrained()) {
        m_state = NodeExecutionState::kStopped;
    }
}

bool ExecutionAdmission::IsDrained() const
{
    return m_active == 0;
}

NodeExecutionState ExecutionAdmission::State() const
{
    return m_state;
}

std::size_t ExecutionAdmission::ActiveCount() const
{
    return m_active;
}

std::size_t ExecutionAdmission::Capacity() const
{
    return m_capacity;
}
}  // namespace dcp

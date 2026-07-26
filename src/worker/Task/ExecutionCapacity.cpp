/**
 * @file ExecutionCapacity.cpp
 * @brief Worker 共享执行容量实现
 */

#include "ExecutionCapacity.h"

#include <algorithm>
#include <utility>

namespace dcp {

ExecutionCapacity::ExecutionCapacity(std::size_t maxTasks) : m_control(std::make_shared<ControlBlock>())
{
    m_control->maxTasks = std::max<std::size_t>(1, maxTasks);
}

std::optional<ExecutionPermit> ExecutionCapacity::TryAcquire()
{
    LoadChangedCallback callback;
    LoadSnapshot snapshot;
    {
        std::lock_guard<bthread::Mutex> lock(m_control->mutex);
        if (m_control->closed || m_control->activeTasks >= m_control->maxTasks) {
            return std::nullopt;
        }
        ++m_control->activeTasks;
        ++m_control->sourceGeneration;
        callback = m_control->changedCallback;
        snapshot = CaptureNoLock(*m_control);
    }
    if (callback) {
        callback(snapshot);
    }
    return ExecutionPermit(m_control);
}

LoadSnapshot ExecutionCapacity::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_control->mutex);
    return CaptureNoLock(*m_control);
}

void ExecutionCapacity::SetChangedCallback(LoadChangedCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_control->mutex);
    m_control->changedCallback = std::move(callback);
}

void ExecutionCapacity::Close()
{
    std::lock_guard<bthread::Mutex> lock(m_control->mutex);
    m_control->closed = true;
}

LoadSnapshot ExecutionCapacity::CaptureNoLock(const ControlBlock& control)
{
    return {control.activeTasks, control.maxTasks, control.sourceGeneration};
}

ExecutionPermit::ExecutionPermit(std::shared_ptr<ExecutionCapacity::ControlBlock> control)
    : m_control(std::move(control))
{
}

ExecutionPermit::~ExecutionPermit()
{
    Release();
}

ExecutionPermit::ExecutionPermit(ExecutionPermit&& other) noexcept : m_control(std::move(other.m_control)) {}

ExecutionPermit& ExecutionPermit::operator=(ExecutionPermit&& other) noexcept
{
    if (this != &other) {
        Release();
        m_control = std::move(other.m_control);
    }
    return *this;
}

void ExecutionPermit::Release()
{
    if (!m_control) {
        return;
    }
    std::shared_ptr<ExecutionCapacity::ControlBlock> control = std::move(m_control);
    ExecutionCapacity::LoadChangedCallback callback;
    LoadSnapshot snapshot;
    {
        std::lock_guard<bthread::Mutex> lock(control->mutex);
        if (control->activeTasks == 0) {
            return;
        }
        --control->activeTasks;
        ++control->sourceGeneration;
        callback = control->changedCallback;
        snapshot = ExecutionCapacity::CaptureNoLock(*control);
    }
    if (callback) {
        callback(snapshot);
    }
}

}  // namespace dcp

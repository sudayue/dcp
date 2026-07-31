/**
 * @file TaskCapacity.cpp
 * @brief Worker 共享执行容量实现
 */

#include "TaskCapacity.h"

#include <algorithm>
#include <utility>

#include "Util/Callback.h"

namespace dcp {

TaskCapacity::TaskCapacity(std::size_t maxTasks) : m_control(std::make_shared<ControlBlock>())
{
    m_control->maxTasks = std::max<std::size_t>(1, maxTasks);
}

std::optional<ExecutionPermit> TaskCapacity::TryAcquire()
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
    InvokeCallbackNoThrow("TaskCapacity.Acquire", callback, snapshot);
    return ExecutionPermit(m_control);
}

LoadSnapshot TaskCapacity::Capture() const
{
    std::lock_guard<bthread::Mutex> lock(m_control->mutex);
    return CaptureNoLock(*m_control);
}

void TaskCapacity::SetChangedCallback(LoadChangedCallback callback)
{
    std::lock_guard<bthread::Mutex> lock(m_control->mutex);
    m_control->changedCallback = std::move(callback);
}

void TaskCapacity::Close()
{
    std::lock_guard<bthread::Mutex> lock(m_control->mutex);
    m_control->closed = true;
}

LoadSnapshot TaskCapacity::CaptureNoLock(const ControlBlock& control)
{
    return {control.activeTasks, control.maxTasks, control.sourceGeneration};
}

ExecutionPermit::ExecutionPermit(std::shared_ptr<TaskCapacity::ControlBlock> control) : m_control(std::move(control)) {}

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
    std::shared_ptr<TaskCapacity::ControlBlock> control = std::move(m_control);
    TaskCapacity::LoadChangedCallback callback;
    LoadSnapshot snapshot;
    {
        std::lock_guard<bthread::Mutex> lock(control->mutex);
        if (control->activeTasks == 0) {
            return;
        }
        --control->activeTasks;
        ++control->sourceGeneration;
        callback = control->changedCallback;
        snapshot = TaskCapacity::CaptureNoLock(*control);
    }
    InvokeCallbackNoThrow("TaskCapacity.Release", callback, snapshot);
}

}  // namespace dcp

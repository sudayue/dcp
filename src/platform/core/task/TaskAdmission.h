/** @brief Worker 任务准入与排空业务状态 */
#ifndef DCP_PLATFORM_CORE_TASK_TASK_ADMISSION_H
#define DCP_PLATFORM_CORE_TASK_TASK_ADMISSION_H
#include "TaskTypes.h"

namespace dcp {
class TaskAdmission
{
public:
    explicit TaskAdmission(std::size_t maxTasks);
    bool Start();
    bool TryAcquire();
    void Release();
    void BeginStop();
    void FinishStop();
    bool IsDrained() const;
    TaskServiceState State() const;
    std::size_t ActiveCount() const;
    std::size_t Capacity() const;

private:
    std::size_t m_capacity;
    std::size_t m_active = 0;
    TaskServiceState m_state = TaskServiceState::kCreated;
};
}  // namespace dcp
#endif

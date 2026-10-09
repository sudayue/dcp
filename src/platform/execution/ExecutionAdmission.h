/** @brief Worker 任务准入与排空业务状态 */
#ifndef DCP_PLATFORM_EXECUTION_EXECUTION_ADMISSION_H
#define DCP_PLATFORM_EXECUTION_EXECUTION_ADMISSION_H
#include <cstddef>

#include "ExecutionTypes.h"

namespace dcp {
class ExecutionAdmission
{
public:
    explicit ExecutionAdmission(std::size_t maxTasks);
    bool Start();
    bool TryAcquire();
    void Release();
    void BeginStop();
    void FinishStop();
    bool IsDrained() const;
    NodeExecutionState State() const;
    std::size_t ActiveCount() const;
    std::size_t Capacity() const;

private:
    std::size_t m_capacity;
    std::size_t m_active = 0;
    NodeExecutionState m_state = NodeExecutionState::kCreated;
};
}  // namespace dcp
#endif

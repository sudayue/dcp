#ifndef DCP_PLATFORM_TASK_TASK_COORDINATOR_OPTIONS_H
#define DCP_PLATFORM_TASK_TASK_COORDINATOR_OPTIONS_H

#include <cstddef>

namespace dcp {
/** @brief 所有根共享的存活记录上限；记录包含根和已终态但尚未排空的任务。 */
struct TaskCoordinatorOptions
{
    std::size_t maxRootTrees = 10000;
    std::size_t maxTaskRecords = 65536;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_TASK_TASK_COORDINATOR_OPTIONS_H

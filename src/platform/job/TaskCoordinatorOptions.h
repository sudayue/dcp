#ifndef DCP_PLATFORM_TASKCOORDINATOROPTIONS_H
#define DCP_PLATFORM_TASKCOORDINATOROPTIONS_H
#include <chrono>
#include <cstddef>
#include <vector>

#include "contracts/ExecutionContract.h"
namespace dcp {
/** @brief 控制配置声明的精确发布依赖；按根发布匹配，接纳时复制冻结。 */
struct TaskDependencyPolicy
{
    execution_contract::ExecutionTarget root;
    std::vector<execution_contract::ExecutionTarget> dependencies;
};

/** @brief 所有根共享的记录与计算信用上限；记录包含根和已终态但尚未排空的任务。 */
struct TaskCoordinatorOptions
{
    std::size_t maxRootTrees = 10000;
    std::size_t maxTaskRecords = 65536;
    std::size_t maxComputeInvocations = 4;
};

}  // namespace dcp
#endif

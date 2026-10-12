#ifndef DCP_PLATFORM_TASKCOORDINATOROPTIONS_H
#define DCP_PLATFORM_TASKCOORDINATOROPTIONS_H
#include <chrono>
#include <cstddef>
#include <vector>

#include "contracts/ExecutionContract.h"
#include "contracts/PluginId.h"
namespace dcp {
/** @brief 跨插件 Internal 操作的逻辑依赖；Public 操作共用整树冻结的在线发布。 */
struct TaskDependencyPolicy
{
    PluginId root;
    std::vector<PluginId> dependencies;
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

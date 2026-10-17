#ifndef DCP_PLATFORM_TASKCOORDINATOROPTIONS_H
#define DCP_PLATFORM_TASKCOORDINATOROPTIONS_H
#include <chrono>
#include <cstddef>
#include <vector>

#include "contracts/PluginContract.h"
namespace dcp {
/** @brief 跨插件 Internal 操作的逻辑依赖；Public 操作共用整树冻结的在线发布。 */
struct TaskDependencyPolicy
{
    std::string root;
    std::vector<std::string> dependencies;
};

/** @brief 所有根共享的存活记录上限；记录包含根和已终态但尚未排空的任务。 */
struct TaskCoordinatorOptions
{
    std::size_t maxRootTrees = 10000;
    std::size_t maxTaskRecords = 65536;
};

}  // namespace dcp
#endif

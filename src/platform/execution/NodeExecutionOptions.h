#ifndef DCP_PLATFORM_NODEEXECUTIONOPTIONS_H
#define DCP_PLATFORM_NODEEXECUTIONOPTIONS_H
#include <chrono>
#include <cstddef>
#include <vector>

#include "contracts/ExecutionContract.h"
namespace dcp {
/** @brief 执行运行时的容量与停止等待策略；核心准入只消费实际任务容量。 */
struct NodeExecutionOptions
{
    std::size_t maxTasks = 4;
    std::size_t maxComputeTasks = 4;
    std::size_t maxScopeRecords = 65536;
    std::chrono::milliseconds shutdownTimeout{5000};
};

}  // namespace dcp
#endif

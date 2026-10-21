#ifndef DCP_PLATFORM_NODEEXECUTIONOPTIONS_H
#define DCP_PLATFORM_NODEEXECUTIONOPTIONS_H
#include <chrono>
#include <cstddef>
#include <vector>

#include "contracts/PluginContract.h"
namespace dcp {
/** @brief 节点通信、业务活动和退出记录分别限额，停止沿用同一整代期限。 */
struct NodeExecutionOptions
{
    std::size_t maxTasks = 4;
    std::size_t maxActiveExecutions = 4;
    std::size_t maxTaskRecords = 65536;
    std::chrono::milliseconds shutdownTimeout{5000};
};

}  // namespace dcp
#endif

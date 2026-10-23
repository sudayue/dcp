#ifndef DCP_PLATFORM_NODEEXECUTIONOPTIONS_H
#define DCP_PLATFORM_NODEEXECUTIONOPTIONS_H
#include <chrono>
#include <cstddef>
namespace dcp {
/** @brief 节点通信和退出记录分别限额，计算并发由插件本地管理。 */
struct NodeExecutionOptions
{
    std::size_t maxTasks = 4;
    std::size_t maxTaskRecords = 65536;
    std::chrono::milliseconds shutdownTimeout{5000};
};

}  // namespace dcp
#endif

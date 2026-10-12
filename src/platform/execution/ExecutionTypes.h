#ifndef DCP_PLATFORM_EXECUTION_EXECUTION_TYPES_H
#define DCP_PLATFORM_EXECUTION_EXECUTION_TYPES_H

#include <cstddef>

namespace dcp {
enum class NodeExecutionState
{
    kCreated,
    kRunning,
    kStopping,
    kStopped,
};

/** @brief 本机投递账本的非权威运维计数；不参与路由、准入或执行授权。 */
struct NodeTaskDeliverySnapshot
{
    std::size_t prepared = 0;
    std::size_t queued = 0;
    std::size_t offered = 0;
    std::size_t receiving = 0;
    std::size_t inputReady = 0;
    std::size_t authorized = 0;
    std::size_t resultReceived = 0;
    std::size_t cancelled = 0;
    std::size_t reported = 0;
    std::size_t pendingConfirmations = 0;
    std::size_t waitingFetch = 0;
    /// 已授予的执行权独立保留；Cancelled 投递也可能计入此数。
    std::size_t executionClaimed = 0;
};

}  // namespace dcp
#endif

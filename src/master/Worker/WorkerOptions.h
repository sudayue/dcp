/** @brief Worker 目录的外围时钟与清理配置 */
#ifndef DCP_MASTER_WORKER_WORKER_OPTIONS_H
#define DCP_MASTER_WORKER_WORKER_OPTIONS_H
#include <chrono>
#include <functional>

namespace dcp {
using WorkerServiceTimePoint = std::chrono::steady_clock::time_point;
using WorkerServiceClockNow = std::function<WorkerServiceTimePoint()>;
struct WorkerServiceOptions
{
    std::chrono::milliseconds heartbeatTimeout{15000};
    std::chrono::milliseconds expirySweepInterval{1000};
    WorkerServiceClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
};
}  // namespace dcp
#endif

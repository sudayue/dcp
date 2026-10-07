/** @brief Master 有界作业运行时配置。 */
#ifndef DCP_PLATFORM_RUNTIME_JOB__JOB_OPTIONS_H
#define DCP_PLATFORM_RUNTIME_JOB__JOB_OPTIONS_H

#include <chrono>
#include <cstddef>
#include <functional>

#include "core/job/JobTable.h"

namespace dcp {
struct JobExecutorOptions
{
    std::size_t maxInflight = 4;
    std::size_t queueCapacity = 1024;
    std::size_t queueMaxPayloadBytes = 256 * 1024 * 1024;
};
/** @brief 注入时钟须为线程安全的只读函数，其捕获资源持续到 Registry 销毁。 */
struct JobRegistryOptions : JobTableOptions
{
    std::function<JobTimePoint()> clockNow = [] { return JobTimePoint::clock::now(); };
    std::function<JobWallTimePoint()> wallClockNow = [] { return JobWallTimePoint::clock::now(); };
};
struct JobServiceOptions
{
    std::chrono::milliseconds sweepInterval{1000};
    JobExecutorOptions executor;
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
};
}  // namespace dcp

#endif  // DCP_PLATFORM_RUNTIME_JOB__JOB_OPTIONS_H

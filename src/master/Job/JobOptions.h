/** @brief Master 作业运行时配置值 */
#ifndef DCP_MASTER_JOB_JOB_OPTIONS_H
#define DCP_MASTER_JOB_JOB_OPTIONS_H
#include <chrono>
#include <cstddef>
#include <functional>

#include "JobTable.h"

namespace dcp {
using JobRegistryClockNow = std::function<std::chrono::steady_clock::time_point()>;
struct JobExecutorOptions
{
    std::size_t workerThreads = 4;
    std::size_t queueCapacity = 1024;
};
struct JobRegistryOptions : JobTableOptions
{
    JobRegistryClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
};
struct JobServiceOptions
{
    std::chrono::milliseconds sweepInterval{1000};
    JobExecutorOptions executor;
    /// 同步 calculate 在途上限：北向 HTTP 线程直呼同步计算，慢 Worker 会长时间占用线程，
    /// 超限立即拒绝以保护探针与短请求的线程余量；异步链路由有界 JobExecutor 自行背压
    std::size_t maxInflightCalculations = 16;
};
}  // namespace dcp
#endif

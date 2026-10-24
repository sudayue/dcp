/** @brief Master 有界作业运行时配置。 */
#ifndef DCP_PLATFORM_JOB_JOB_OPTIONS_H
#define DCP_PLATFORM_JOB_JOB_OPTIONS_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>

#include "JobTable.h"

namespace dcp {
namespace memory {
class MemoryBudget;
}
namespace storage {
class FileStore;
}
struct JobExecutorOptions
{
    std::size_t queueCapacity = 1024;
    /// 所有待派发任务输入的总容量，单位字节。
    std::size_t queueMaxPayloadSize = 256 * 1024 * 1024;
    std::shared_ptr<memory::MemoryBudget> memoryBudget{};
    std::shared_ptr<storage::FileStore> payloadStore{};
    std::size_t prefetchCount = 4;
};
/** @brief 注入时钟须为线程安全的只读函数，其捕获资源持续到 Registry 销毁。 */
struct JobRegistryOptions : JobTableOptions
{
    /// 结果接收和 HTTP 发送共享同一份进程内存预算。
    std::shared_ptr<memory::MemoryBudget> memoryBudget;
    std::function<JobTimePoint()> clockNow = [] { return JobTimePoint::clock::now(); };
};
struct JobServiceOptions
{
    std::chrono::milliseconds sweepInterval{1000};
    JobExecutorOptions executor;
    /// 单次根输入上限，单位字节。
    std::size_t maxPayloadSize = 16 * 1024 * 1024;
    /// 根结果完整接收上限，单位字节。
    std::size_t maxResultSize = 128 * 1024 * 1024;
    std::shared_ptr<memory::MemoryBudget> memoryBudget{};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_OPTIONS_H

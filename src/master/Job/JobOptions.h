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
    std::size_t maxInflight = 4;
    std::size_t queueCapacity = 1024;
    /// 异步排队 payload 总字节预算：每个闭包各持一份完整输入，queueCapacity 只约束条数，
    /// 无法约束内存（默认 1024 条 × 16 MiB 输入即 16 GiB），因此条数与字节必须同时满足
    std::size_t queueMaxPayloadBytes = 256 * 1024 * 1024;
};
struct JobRegistryOptions : JobTableOptions
{
    JobRegistryClockNow clockNow = []() { return std::chrono::steady_clock::now(); };
};
struct JobServiceOptions
{
    std::chrono::milliseconds sweepInterval{1000};
    JobExecutorOptions executor;
    /// 同步 HTTP calculate 在途上限：HTTP 线程等待回调结果，慢 Worker 会长时间占用线程，
    /// 超限立即拒绝以保护探针与短请求的线程余量；异步链路由有界 JobExecutor 自行背压
    std::size_t maxInflightCalculations = 16;
    /// 单次输入字节上限：先做长度等廉价拒绝再解析，避免为超大输入付出 DOM 解析成本
    std::size_t maxPayloadBytes = 16 * 1024 * 1024;
    /** @brief 停机排空诊断阈值；到期告警后继续等待，绝不提前销毁被引用对象 */
    std::chrono::milliseconds stopDrainTimeout{30000};
};
}  // namespace dcp
#endif

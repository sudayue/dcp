/**
 * @file Metrics.cpp
 * @brief DCP 核心业务指标定义
 *
 * bvar 指标在进程生命周期内持续聚合，无需手动初始化/销毁。
 * 指标自动暴露在 brpc Server 的 /vars 端点。
 */

#include "Metrics.h"

namespace dcp {
namespace metrics {

// ==================== 作业指标 ====================

bvar::Adder<int64_t> jobSubmitted("dcp_job_submitted");
bvar::Adder<int64_t> jobSucceeded("dcp_job_succeeded");
bvar::Adder<int64_t> jobFailed("dcp_job_failed");
bvar::Status<int64_t> jobRunningCount("dcp_job_running_count", 0);
bvar::LatencyRecorder jobLatency("dcp_job_latency_ms");

// ==================== Worker 指标 ====================

bvar::Status<int64_t> workerCount("dcp_worker_count", 0);
bvar::Adder<int64_t> dispatchRpcFailed("dcp_dispatch_rpc_failed");

}  // namespace metrics
}  // namespace dcp

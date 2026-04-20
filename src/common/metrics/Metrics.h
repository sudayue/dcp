/**
 * @file Metrics.h
 * @brief DCP 核心业务指标
 *
 * 基于 brpc bvar 提供内置的 /vars 端点暴露指标。
 * 所有指标以 "dcp_" 为前缀，便于在监控面板筛选。
 *
 * @section metrics_usage 使用方式
 *
 * 在业务代码中引用指标即可，bvar 会自动聚合：
 * @code
 *   dcp::metrics::jobSubmitted << 1;       // 递增提交计数
 *   dcp::metrics::jobLatency << latencyMs; // 记录延迟
 * @endcode
 *
 * 指标可通过 http://\<host\>:\<port\>/vars 查看。
 */

#ifndef DCP_COMMON_METRICS_METRICS_H
#define DCP_COMMON_METRICS_METRICS_H

#include <bvar/bvar.h>
#include <bvar/latency_recorder.h>
#include <bvar/reducer.h>
#include <bvar/status.h>

namespace dcp {
namespace metrics {

// ==================== 作业指标 ====================

/// 作业提交总数
extern bvar::Adder<int64_t> jobSubmitted;

/// 作业成功总数
extern bvar::Adder<int64_t> jobSucceeded;

/// 作业失败总数
extern bvar::Adder<int64_t> jobFailed;

/// 当前运行中作业数
extern bvar::Status<int64_t> jobRunningCount;

/// 作业执行延迟（从提交到完成的毫秒数）
extern bvar::LatencyRecorder jobLatency;

// ==================== Worker 指标 ====================

/// 注册的 Worker 总数
extern bvar::Status<int64_t> workerCount;

/// 作业分发 RPC 失败总数
extern bvar::Adder<int64_t> dispatchRpcFailed;

}  // namespace metrics
}  // namespace dcp

#endif  // DCP_COMMON_METRICS_METRICS_H

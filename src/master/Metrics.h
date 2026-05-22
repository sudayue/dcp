/**
 * @file Metrics.h
 * @brief DCP 核心业务指标
 */

#ifndef DCP_MASTER_METRICS_H
#define DCP_MASTER_METRICS_H

#include <string>

#include <bvar/bvar.h>
#include <bvar/latency_recorder.h>
#include <bvar/reducer.h>
#include <bvar/status.h>

namespace dcp {
namespace metrics {

// ==================== 作业指标 ====================

extern bvar::Adder<int64_t> jobSubmitted;
extern bvar::Adder<int64_t> jobSucceeded;
extern bvar::Adder<int64_t> jobFailed;
extern bvar::Status<int64_t> jobRunningCount;
extern bvar::LatencyRecorder jobLatency;

// ==================== 分发指标 ====================

/// 作业从提交到开始分发的等待延迟
extern bvar::LatencyRecorder queueWaitLatency;

/// 分发 RPC 失败总数
extern bvar::Adder<int64_t> dispatchRpcFailed;

// ==================== Worker 指标 ====================

extern bvar::Status<int64_t> workerCount;

// ==================== 按算法维度指标 ====================

/**
 * @brief 记录按算法维度的指标
 *
 * 使用时传入算法名，内部自动创建或查找对应的 bvar。
 */
void RecordJobSubmitted(const std::string& algorithm);
void RecordJobCompleted(const std::string& algorithm, bool success, int64_t latencyMs);

}  // namespace metrics
}  // namespace dcp

#endif  // DCP_MASTER_METRICS_H

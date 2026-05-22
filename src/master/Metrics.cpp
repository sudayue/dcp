/**
 * @file Metrics.cpp
 * @brief DCP 核心业务指标定义
 */

#include "Metrics.h"

#include <map>
#include <mutex>

namespace dcp {
namespace metrics {

// ==================== 作业指标 ====================

bvar::Adder<int64_t> jobSubmitted("dcp_job_submitted");
bvar::Adder<int64_t> jobSucceeded("dcp_job_succeeded");
bvar::Adder<int64_t> jobFailed("dcp_job_failed");
bvar::Status<int64_t> jobRunningCount("dcp_job_running_count", 0);
bvar::LatencyRecorder jobLatency("dcp_job_latency_ms");

// ==================== 分发指标 ====================

bvar::LatencyRecorder queueWaitLatency("dcp_queue_wait_latency_ms");
bvar::Adder<int64_t> dispatchRpcFailed("dcp_dispatch_rpc_failed");

// ==================== Worker 指标 ====================

bvar::Status<int64_t> workerCount("dcp_worker_count", 0);

// ==================== 按算法维度指标 ====================

namespace {

std::mutex g_algoMetricsMutex;
std::map<std::string, bvar::Adder<int64_t>*> g_algoSubmittedMap;
std::map<std::string, bvar::Adder<int64_t>*> g_algoSucceededMap;
std::map<std::string, bvar::Adder<int64_t>*> g_algoFailedMap;
std::map<std::string, bvar::LatencyRecorder*> g_algoLatencyMap;

template <typename T>
T* GetOrCreateMetric(const std::string& algorithm,
                     std::map<std::string, T*>& cache,
                     const std::string& metricType) {
    std::lock_guard<std::mutex> lock(g_algoMetricsMutex);
    auto it = cache.find(algorithm);
    if (it != cache.end()) return it->second;

    std::string name = "dcp_algo_" + algorithm + "_" + metricType;
    T* metric = new T(name.c_str());
    cache[algorithm] = metric;
    return metric;
}

}  // namespace

void RecordJobSubmitted(const std::string& algorithm) {
    auto* adder = GetOrCreateMetric<bvar::Adder<int64_t>>(
        algorithm, g_algoSubmittedMap, "submitted");
    if (adder) *adder << 1;
}

void RecordJobCompleted(const std::string& algorithm, bool success, int64_t latencyMs) {
    if (success) {
        auto* adder = GetOrCreateMetric<bvar::Adder<int64_t>>(
            algorithm, g_algoSucceededMap, "succeeded");
        if (adder) *adder << 1;
    } else {
        auto* adder = GetOrCreateMetric<bvar::Adder<int64_t>>(
            algorithm, g_algoFailedMap, "failed");
        if (adder) *adder << 1;
    }
    auto* recorder = GetOrCreateMetric<bvar::LatencyRecorder>(
        algorithm, g_algoLatencyMap, "latency_ms");
    if (recorder) *recorder << latencyMs;
}

}  // namespace metrics
}  // namespace dcp

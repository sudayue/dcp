/**
 * @file RetryPolicy.cpp
 * @brief 重试策略实现
 */

#include "policy/RetryPolicy.h"

namespace dcp {

/// 默认重试间隔：1s, 5s, 30s, 60s, 120s（支持 5 次重试）
namespace {
const uint64_t kDefaultIntervals[] = {1000, 5000, 30000, 60000, 120000};
const size_t kDefaultIntervalCount = sizeof(kDefaultIntervals) / sizeof(kDefaultIntervals[0]);
}  // namespace

/**
 * @brief 构造函数
 */
RetryPolicy::RetryPolicy()
    : m_maxRetry(5),
      m_intervals(kDefaultIntervals, kDefaultIntervals + kDefaultIntervalCount) {}

/**
 * @brief 计算下次重试等待时间
 * @param attempt 当前尝试次数
 * @return 等待时间（毫秒）
 */
uint64_t RetryPolicy::NextRetryDelayMs(uint32_t attempt) const {
    if (m_intervals.empty()) {
        return 1000;  // 默认 1 秒
    }
    if (attempt >= static_cast<uint32_t>(m_intervals.size())) {
        return m_intervals.back();  // 使用最大间隔
    }
    return m_intervals[attempt];
}

/**
 * @brief 检查是否可继续重试
 * @param attempt 当前尝试次数
 * @return true 表示可以重试
 */
bool RetryPolicy::CanRetry(uint32_t attempt) const {
    return attempt < m_maxRetry;
}

/**
 * @brief 设置最大重试次数
 * @param maxRetry 最大重试次数
 */
void RetryPolicy::SetMaxRetry(uint32_t maxRetry) {
    m_maxRetry = maxRetry;
}

/**
 * @brief 获取最大重试次数
 * @return 最大重试次数
 */
uint32_t RetryPolicy::GetMaxRetry() const {
    return m_maxRetry;
}

/**
 * @brief 设置重试间隔序列
 * @param intervalsMs 间隔数组（毫秒）
 */
void RetryPolicy::SetIntervals(const std::vector<uint64_t>& intervalsMs) {
    m_intervals = intervalsMs;
}

}  // namespace dcp

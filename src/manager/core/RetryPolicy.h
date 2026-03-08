#ifndef DCP_MANAGER_CORE_RETRY_POLICY_H
#define DCP_MANAGER_CORE_RETRY_POLICY_H

#include <cstdint>
#include <vector>

namespace dcp {

/**
 * @file RetryPolicy.h
 * @brief 重试策略定义
 * 
 * 提供可配置的重试次数和间隔时间，支持指数退避算法。
 */

/**
 * @brief 重试策略类
 * 
 * 用于控制任务失败后的重试行为：
 * - 最大重试次数
 * - 重试间隔时间（支持指数退避）
 */
class RetryPolicy {
public:
    /**
     * @brief 构造函数
     * 
     * 默认配置：最大重试 5 次，间隔 [1000, 2000, 4000, 8000, 16000] 毫秒
     */
    RetryPolicy();
    ~RetryPolicy() = default;

    /**
     * @brief 计算指定 attempt 的下一次重试等待时间
     * @param attempt 当前尝试次数（从 0 开始计数）
     * @return 下次重试前的等待时间（毫秒）
     */
    uint64_t NextRetryDelayMs(uint32_t attempt) const;

    /**
     * @brief 检查是否可以继续重试
     * @param attempt 当前尝试次数
     * @return true 表示可以重试，false 表示已达到最大重试次数
     */
    bool CanRetry(uint32_t attempt) const;

    /**
     * @brief 设置最大重试次数
     * @param maxRetry 最大重试次数
     */
    void SetMaxRetry(uint32_t maxRetry);
    
    /**
     * @brief 获取最大重试次数
     * @return 最大重试次数
     */
    uint32_t GetMaxRetry() const;

    /**
     * @brief 设置重试间隔序列
     * @param intervalsMs 重试间隔数组（毫秒），intervals[i] 表示第 i 次重试的等待时间
     * 
     * 示例：{1000, 2000, 4000} 表示第 0 次重试等 1s，第 1 次等 2s，第 2 次等 4s
     */
    void SetIntervals(const std::vector<uint64_t>& intervalsMs);

private:
    uint32_t m_maxRetry;               ///< 最大重试次数，默认 5
    std::vector<uint64_t> m_intervals; ///< 重试间隔序列（毫秒）
};

}  // namespace dcp

#endif  // DCP_MANAGER_CORE_RETRY_POLICY_H

/**
 * @file RetryPolicyTest.cpp
 * @brief RetryPolicy 单元测试（从 Phase3Test 迁移）
 * 
 * 测试重试策略的配置和行为，包括：
 * - 最大重试次数配置
 * - 指数退避延迟计算
 * - 自定义重试间隔
 */

#include <gtest/gtest.h>
#include "policy/RetryPolicy.h"

namespace dcp {

// ==================== 默认重试策略测试 ====================

TEST(RetryPolicyTest, DefaultMaxRetry) {
    RetryPolicy policy;
    // CanRetry(attempt) 返回 attempt < maxRetry
    // maxRetry=5, so attempts 0-4 are retryable
    EXPECT_TRUE(policy.CanRetry(0));
    EXPECT_TRUE(policy.CanRetry(1));
    EXPECT_TRUE(policy.CanRetry(2));
    EXPECT_TRUE(policy.CanRetry(3));
    EXPECT_TRUE(policy.CanRetry(4));
    EXPECT_FALSE(policy.CanRetry(5));  // 5 < 5 is false
    EXPECT_FALSE(policy.CanRetry(6));
}

TEST(RetryPolicyTest, DefaultIntervals) {
    RetryPolicy policy;
    // 默认间隔: 1s, 5s, 30s, 60s, 120s
    EXPECT_EQ(policy.NextRetryDelayMs(0), 1000);
    EXPECT_EQ(policy.NextRetryDelayMs(1), 5000);
    EXPECT_EQ(policy.NextRetryDelayMs(2), 30000);
    EXPECT_EQ(policy.NextRetryDelayMs(3), 60000);
    EXPECT_EQ(policy.NextRetryDelayMs(4), 120000);
    // 超过配置间隔时使用最后一个
    EXPECT_EQ(policy.NextRetryDelayMs(5), 120000);
    EXPECT_EQ(policy.NextRetryDelayMs(10), 120000);
}

// ==================== 可配置重试次数测试 ====================

TEST(RetryPolicyTest, ConfigurableMaxRetry) {
    RetryPolicy policy;
    policy.SetMaxRetry(3);
    // CanRetry(attempt) 返回 attempt < maxRetry
    // maxRetry=3, so attempts 0-2 are retryable
    EXPECT_TRUE(policy.CanRetry(0));
    EXPECT_TRUE(policy.CanRetry(1));
    EXPECT_TRUE(policy.CanRetry(2));
    EXPECT_FALSE(policy.CanRetry(3));  // 3 < 3 is false
    EXPECT_FALSE(policy.CanRetry(4));
}

TEST(RetryPolicyTest, MaxRetryZero) {
    RetryPolicy policy;
    policy.SetMaxRetry(0);
    // maxRetry=0，不允许任何重试
    EXPECT_FALSE(policy.CanRetry(0));
    EXPECT_FALSE(policy.CanRetry(1));
}

TEST(RetryPolicyTest, MaxRetryOne) {
    RetryPolicy policy;
    policy.SetMaxRetry(1);
    // maxRetry=1，只允许第一次尝试（attempt=0）
    EXPECT_TRUE(policy.CanRetry(0));
    EXPECT_FALSE(policy.CanRetry(1));
}

TEST(RetryPolicyTest, MaxRetryLarge) {
    RetryPolicy policy;
    policy.SetMaxRetry(100);
    EXPECT_TRUE(policy.CanRetry(0));
    EXPECT_TRUE(policy.CanRetry(50));
    EXPECT_TRUE(policy.CanRetry(99));
    EXPECT_FALSE(policy.CanRetry(100));
}

// ==================== 指数退避测试 ====================

TEST(RetryPolicyTest, ExponentialBackoff) {
    RetryPolicy policy;
    // 默认间隔: 1s, 5s, 30s, 60s, 120s
    EXPECT_EQ(policy.NextRetryDelayMs(0), 1000);
    EXPECT_EQ(policy.NextRetryDelayMs(1), 5000);
    EXPECT_EQ(policy.NextRetryDelayMs(2), 30000);
    EXPECT_EQ(policy.NextRetryDelayMs(3), 60000);
    EXPECT_EQ(policy.NextRetryDelayMs(4), 120000);
    // 超过配置间隔时使用最后一个
    EXPECT_EQ(policy.NextRetryDelayMs(5), 120000);
}

// ==================== 自定义重试间隔测试 ====================

TEST(RetryPolicyTest, CustomIntervals) {
    RetryPolicy policy;
    std::vector<uint64_t> customIntervals = {500, 1000, 2000};
    policy.SetIntervals(customIntervals);
    EXPECT_EQ(policy.NextRetryDelayMs(0), 500);
    EXPECT_EQ(policy.NextRetryDelayMs(1), 1000);
    EXPECT_EQ(policy.NextRetryDelayMs(2), 2000);
    EXPECT_EQ(policy.NextRetryDelayMs(3), 2000);  // 超过时使用最后一个
}

TEST(RetryPolicyTest, CustomIntervals_SingleInterval) {
    RetryPolicy policy;
    std::vector<uint64_t> customIntervals = {1500};
    policy.SetIntervals(customIntervals);
    EXPECT_EQ(policy.NextRetryDelayMs(0), 1500);
    EXPECT_EQ(policy.NextRetryDelayMs(1), 1500);
    EXPECT_EQ(policy.NextRetryDelayMs(5), 1500);
}

TEST(RetryPolicyTest, CustomIntervals_EmptyVector) {
    RetryPolicy policy;
    std::vector<uint64_t> customIntervals;
    policy.SetIntervals(customIntervals);
    // 空向量应该使用某个默认值或保持原有默认值
    // 具体行为取决于实现，这里测试不崩溃即可
    EXPECT_NO_THROW(policy.NextRetryDelayMs(0));
}

TEST(RetryPolicyTest, CustomIntervals_LongList) {
    RetryPolicy policy;
    std::vector<uint64_t> customIntervals = {100, 200, 300, 400, 500, 1000, 2000, 5000};
    policy.SetIntervals(customIntervals);
    EXPECT_EQ(policy.NextRetryDelayMs(0), 100);
    EXPECT_EQ(policy.NextRetryDelayMs(3), 400);
    EXPECT_EQ(policy.NextRetryDelayMs(7), 5000);
    EXPECT_EQ(policy.NextRetryDelayMs(10), 5000);  // 超过时使用最后一个
}

// ==================== 综合测试 ====================

TEST(RetryPolicyTest, MaxRetryAndIntervalsWorkTogether) {
    RetryPolicy policy;
    policy.SetMaxRetry(3);
    std::vector<uint64_t> customIntervals = {200, 400, 800};
    policy.SetIntervals(customIntervals);
    
    // 验证 CanRetry
    EXPECT_TRUE(policy.CanRetry(0));
    EXPECT_TRUE(policy.CanRetry(1));
    EXPECT_TRUE(policy.CanRetry(2));
    EXPECT_FALSE(policy.CanRetry(3));
    
    // 验证延迟
    EXPECT_EQ(policy.NextRetryDelayMs(0), 200);
    EXPECT_EQ(policy.NextRetryDelayMs(1), 400);
    EXPECT_EQ(policy.NextRetryDelayMs(2), 800);
}

TEST(RetryPolicyTest, MultipleSetOperations) {
    RetryPolicy policy;
    
    // 第一次设置
    policy.SetMaxRetry(2);
    EXPECT_TRUE(policy.CanRetry(0));
    EXPECT_FALSE(policy.CanRetry(2));
    
    // 第二次设置（覆盖）
    policy.SetMaxRetry(5);
    EXPECT_TRUE(policy.CanRetry(0));
    EXPECT_TRUE(policy.CanRetry(2));
    EXPECT_TRUE(policy.CanRetry(4));
    EXPECT_FALSE(policy.CanRetry(5));
}

}  // namespace dcp

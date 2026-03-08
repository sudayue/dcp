/**
 * @file LeaseManagerTest.cpp
 * @brief LeaseManager 单元测试（从 Phase3Test 迁移）
 * 
 * 测试租约管理器的功能，包括：
 * - 租约截止时间计算
 * - Start/Stop 生命周期管理
 * - 后台线程定时回收任务（简单验证）
 */

#include <gtest/gtest.h>
#include "core/LeaseManager.h"
#include "store/ManagerStore.h"
#include <chrono>
#include <thread>

namespace dcp {

// 辅助函数：创建 ManagerStore
ManagerStore CreateTestStore() {
    return ManagerStore([]() -> uint64_t {
        return std::chrono::steady_clock::now().time_since_epoch().count() / 1000000;
    });
}

// ==================== 租约截止时间计算测试 ====================

TEST(LeaseManagerTest, ComputeDeadline) {
    auto nowMsProvider = []() -> uint64_t { return 1000000; };
    auto store = CreateTestStore();
    LeaseManager manager(&store, 30000, nowMsProvider);  // 30秒租约
    
    uint64_t deadline = manager.ComputeDeadline(1000000);
    EXPECT_EQ(deadline, 1030000);
}

TEST(LeaseManagerTest, ComputeDeadline_ZeroTimeout) {
    auto nowMsProvider = []() -> uint64_t { return 1000000; };
    auto store = CreateTestStore();
    LeaseManager manager(&store, 0, nowMsProvider);  // 0秒租约
    
    uint64_t deadline = manager.ComputeDeadline(1000000);
    EXPECT_EQ(deadline, 1000000);
}

TEST(LeaseManagerTest, ComputeDeadline_LargeTimeout) {
    auto nowMsProvider = []() -> uint64_t { return 1000000; };
    auto store = CreateTestStore();
    LeaseManager manager(&store, 3600000, nowMsProvider);  // 1小时租约
    
    uint64_t deadline = manager.ComputeDeadline(1000000);
    EXPECT_EQ(deadline, 4600000);
}

TEST(LeaseManagerTest, ComputeDeadline_DifferentStartTimes) {
    auto nowMsProvider = []() -> uint64_t { return 1000000; };
    auto store = CreateTestStore();
    LeaseManager manager(&store, 10000, nowMsProvider);  // 10秒租约
    
    uint64_t deadline1 = manager.ComputeDeadline(1000000);
    uint64_t deadline2 = manager.ComputeDeadline(2000000);
    uint64_t deadline3 = manager.ComputeDeadline(3000000);
    
    EXPECT_EQ(deadline1, 1010000);
    EXPECT_EQ(deadline2, 2010000);
    EXPECT_EQ(deadline3, 3010000);
}

// ==================== 生命周期管理测试 ====================

TEST(LeaseManagerTest, StartStop) {
    auto store = CreateTestStore();
    LeaseManager manager(&store, 30000, []() -> uint64_t { return 0; });
    
    manager.Start();
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    manager.Stop();
    // 成功停止即测试通过
}

TEST(LeaseManagerTest, StartStopMultipleTimes) {
    auto store = CreateTestStore();
    LeaseManager manager(&store, 30000, []() -> uint64_t { return 0; });
    
    // 第一次启动和停止
    manager.Start();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    manager.Stop();
    
    // 第二次启动和停止
    manager.Start();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    manager.Stop();
}

TEST(LeaseManagerTest, StopWithoutStart) {
    auto store = CreateTestStore();
    LeaseManager manager(&store, 30000, []() -> uint64_t { return 0; });
    
    // 直接停止（未启动）不应该崩溃
    EXPECT_NO_THROW(manager.Stop());
}

TEST(LeaseManagerTest, DoubleStop) {
    auto store = CreateTestStore();
    LeaseManager manager(&store, 30000, []() -> uint64_t { return 0; });
    
    manager.Start();
    manager.Stop();
    // 重复停止不应该崩溃
    EXPECT_NO_THROW(manager.Stop());
}

// ==================== 租约超时处理测试 ====================

TEST(LeaseManagerTest, LeaseManagerRunsInBackground) {
    auto store = CreateTestStore();
    LeaseManager manager(&store, 1000, []() -> uint64_t { 
        return std::chrono::steady_clock::now().time_since_epoch().count() / 1000000; 
    });
    
    manager.Start();
    
    // 等待一段时间，确保后台线程在运行
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    
    manager.Stop();
    // 如果没有崩溃，说明后台线程正常工作
}

TEST(LeaseManagerTest, ShortLeaseTimeout) {
    auto store = CreateTestStore();
    // 使用非常短的租约超时（100ms）
    LeaseManager manager(&store, 100, []() -> uint64_t { 
        return std::chrono::steady_clock::now().time_since_epoch().count() / 1000000; 
    });
    
    manager.Start();
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    manager.Stop();
}

// ==================== 边界条件测试 ====================

TEST(LeaseManagerTest, VeryLargeLeaseTimeout) {
    auto store = CreateTestStore();
    // 使用非常大的租约超时（1小时）
    LeaseManager manager(&store, 3600000, []() -> uint64_t { return 1000000; });
    
    manager.Start();
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    manager.Stop();
}

TEST(LeaseManagerTest, RapidStartStop) {
    auto store = CreateTestStore();
    LeaseManager manager(&store, 1000, []() -> uint64_t { return 0; });
    
    // 快速启动和停止多次
    for (int i = 0; i < 5; ++i) {
        manager.Start();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        manager.Stop();
    }
}

}  // namespace dcp

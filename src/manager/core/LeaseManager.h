#ifndef DCP_MANAGER_CORE_LEASE_MANAGER_H
#define DCP_MANAGER_CORE_LEASE_MANAGER_H

#include <atomic>
#include <cstdint>
#include <functional>

#include "bthread/bthread.h"
#include "bthread/unstable.h"

namespace dcp {

class ManagerStore;

/**
 * @file LeaseManager.h
 * @brief 租约管理器定义
 * 
 * 租约管理器负责后台扫描过期任务并回收，保证任务不会因为 Worker 失联而永久悬挂。
 * 
 * 设计要点：
 * 1. 使用 bthread_timer_add 定时扫描所有 LEASED/RUNNING 状态的任务
 * 2. 发现租约过期的任务，回收至 PENDING 状态
 * 3. 支持优雅启动和停止
 * 
 * Phase4: 改为使用 ManagerStore 存储，支持持久化存储
 * Phase5: 使用 TaskDispatcher 重新分发任务
 */

/**
 * @brief 租约管理器类
 * 
 * 使用 bthread_timer_add 定时扫描任务租约，回收过期任务。
 */
class LeaseManager {
public:
    /**
     * @brief 构造函数
     * @param store 存储接口指针（不拥有所有权）
     * @param leaseTimeoutMs 租约有效期（毫秒）
     * @param nowMsProvider 毫秒时钟回调
     */
    LeaseManager(ManagerStore* store,
                 uint64_t leaseTimeoutMs,
                 const std::function<uint64_t()>& nowMsProvider);
    
    ~LeaseManager();

    /**
     * @brief 启动定时扫描
     */
    void Start();

    /**
     * @brief 停止定时扫描
     */
    void Stop();

    /**
     * @brief 计算租约截止时间
     * @param nowMs 当前时间（毫秒）
     * @return 租约截止时间（毫秒）
     */
    uint64_t ComputeDeadline(uint64_t nowMs) const;

    /**
     * @brief 获取租约有效期
     * @return 租约有效期（毫秒）
     */
    uint64_t GetLeaseTimeoutMs() const;
    
private:
    /**
     * @brief 定时器回调包装函数
     * @param arg LeaseManager 指针
     */
    static void OnTimerWrapper(void* arg);

    /**
     * @brief 调度下一次扫描
     */
    void ScheduleNextScan();

    /**
     * @brief 执行一次扫描
     */
    void DoScan();

    ManagerStore* m_store;                        ///< 存储接口（不拥有所有权）
    uint64_t m_leaseTimeoutMs;                    ///< 租约有效期（毫秒）
    std::function<uint64_t()> m_nowMsProvider;    ///< 时钟回调
    std::atomic<bool> m_running;                  ///< 运行标志
    bthread_timer_t m_timerId;                    ///< bthread 定时器 ID
    
    // 配置常量
    static constexpr uint64_t kScanIntervalMs = 1000;         ///< 扫描间隔（毫秒）
};

}  // namespace dcp

#endif  // DCP_MANAGER_CORE_LEASE_MANAGER_H

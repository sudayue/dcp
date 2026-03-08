/**
 * @file LeaseManager.cpp
 * @brief 租约管理器实现
 */

#include "core/LeaseManager.h"

#include "butil/logging.h"
#include "butil/time.h"
#include "store/ManagerStore.h"

namespace dcp {

/**
 * @brief 构造函数
 */
LeaseManager::LeaseManager(ManagerStore* store,
                           uint64_t leaseTimeoutMs,
                           const std::function<uint64_t()>& nowMsProvider)
    : m_store(store),
      m_leaseTimeoutMs(leaseTimeoutMs),
      m_nowMsProvider(nowMsProvider),
      m_running(false),
      m_timerId(0) {}

/**
 * @brief 析构函数
 */
LeaseManager::~LeaseManager() {
    Stop();
}

/**
 * @brief 启动定时扫描
 */
void LeaseManager::Start() {
    if (m_running.exchange(true)) {
        return;  // 已经在运行
    }
    ScheduleNextScan();
    LOG(INFO) << "LeaseManager started";
}

/**
 * @brief 停止定时扫描
 */
void LeaseManager::Stop() {
    if (!m_running.exchange(false)) {
        return;  // 已经停止
    }
    // 取消定时器
    if (m_timerId != 0) {
        bthread_timer_del(m_timerId);
        m_timerId = 0;
    }
    LOG(INFO) << "LeaseManager stopped";
}

/**
 * @brief 计算租约截止时间
 * @param nowMs 当前时间
 * @return 截止时间
 */
uint64_t LeaseManager::ComputeDeadline(uint64_t nowMs) const {
    return nowMs + m_leaseTimeoutMs;
}

/**
 * @brief 获取租约有效期
 * @return 租约有效期（毫秒）
 */
uint64_t LeaseManager::GetLeaseTimeoutMs() const {
    return m_leaseTimeoutMs;
}

/**
 * @brief 定时器回调包装函数
 */
void LeaseManager::OnTimerWrapper(void* arg) {
    auto* self = static_cast<LeaseManager*>(arg);
    if (!self->m_running.load()) {
        return;
    }
    
    // 执行扫描
    self->DoScan();
    
    // 重新注册定时器
    if (self->m_running.load()) {
        self->ScheduleNextScan();
    }
}

/**
 * @brief 调度下一次扫描
 */
void LeaseManager::ScheduleNextScan() {
    timespec ts = butil::milliseconds_from_now(kScanIntervalMs);
    int rc = bthread_timer_add(&m_timerId, ts, &LeaseManager::OnTimerWrapper, this);
    if (rc != 0) {
        LOG(ERROR) << "Failed to schedule lease scan timer: " << rc;
    }
}

/**
 * @brief 执行一次扫描
 */
void LeaseManager::DoScan() {
    if (!m_store) {
        return;
    }
    
    uint64_t nowMs = m_nowMsProvider();
    m_store->RecoverExpiredTasks(nowMs);
}

}  // namespace dcp

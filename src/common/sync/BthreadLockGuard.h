/**
 * @file BthreadLockGuard.h
 * @brief RAII guards for bthread synchronization primitives
 *
 * In a bthread environment, std::mutex/std::shared_mutex block the underlying
 * pthread, starving other bthreads on the same thread. These guards wrap
 * bthread_rwlock_t and bthread_mutex_t which yield the bthread on contention.
 */

#ifndef DCP_COMMON_SYNC_BTHREAD_LOCK_GUARD_H
#define DCP_COMMON_SYNC_BTHREAD_LOCK_GUARD_H

#include "bthread/bthread.h"

namespace dcp {

class BthreadRwlockReadGuard {
public:
    explicit BthreadRwlockReadGuard(bthread_rwlock_t* lock) : m_lock(lock) {
        bthread_rwlock_rdlock(m_lock);
    }
    ~BthreadRwlockReadGuard() { bthread_rwlock_unlock(m_lock); }
    BthreadRwlockReadGuard(const BthreadRwlockReadGuard&) = delete;
    BthreadRwlockReadGuard& operator=(const BthreadRwlockReadGuard&) = delete;
private:
    bthread_rwlock_t* m_lock;
};

class BthreadRwlockWriteGuard {
public:
    explicit BthreadRwlockWriteGuard(bthread_rwlock_t* lock) : m_lock(lock) {
        bthread_rwlock_wrlock(m_lock);
    }
    ~BthreadRwlockWriteGuard() { bthread_rwlock_unlock(m_lock); }
    BthreadRwlockWriteGuard(const BthreadRwlockWriteGuard&) = delete;
    BthreadRwlockWriteGuard& operator=(const BthreadRwlockWriteGuard&) = delete;
private:
    bthread_rwlock_t* m_lock;
};

class BthreadMutexGuard {
public:
    explicit BthreadMutexGuard(bthread_mutex_t* lock) : m_lock(lock) {
        bthread_mutex_lock(m_lock);
    }
    ~BthreadMutexGuard() { bthread_mutex_unlock(m_lock); }
    BthreadMutexGuard(const BthreadMutexGuard&) = delete;
    BthreadMutexGuard& operator=(const BthreadMutexGuard&) = delete;
private:
    bthread_mutex_t* m_lock;
};

}  // namespace dcp

#endif  // DCP_COMMON_SYNC_BTHREAD_LOCK_GUARD_H

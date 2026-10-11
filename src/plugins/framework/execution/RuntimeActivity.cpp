
#include "RuntimeActivity.h"

#include <mutex>
#include <stdexcept>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

namespace dcp::plugin {

struct RuntimeActivity::Impl
{
    explicit Impl(std::size_t value)
        : capacity(value)
    {
        if (capacity == 0) {
            throw std::invalid_argument("业务执行容量必须为正");
        }
    }
    mutable bthread::Mutex mutex;
    bthread::ConditionVariable condition;
    std::size_t capacity;
    std::size_t active = 0;
};

RuntimeActivity::RuntimeActivity(std::size_t capacity)
    : m_impl(std::make_unique<Impl>(capacity))
{
}

RuntimeActivity::~RuntimeActivity() = default;

bool RuntimeActivity::Enter(const std::function<bool()>& stopRequested)
{
    while (true) {
        // 外部停止查询在锁外执行，允许查询 Runtime/Gate 状态；不能在 gate 锁内重入。
        if (stopRequested && stopRequested()) {
            return false;
        }
        std::unique_lock<bthread::Mutex> lock(m_impl->mutex);
        if (m_impl->active < m_impl->capacity) {
            ++m_impl->active;
            return true;
        }
        m_impl->condition.wait_for(lock, 10000);
    }
}

void RuntimeActivity::Leave()
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    if (m_impl->active == 0) {
        throw std::logic_error("业务执行容量重复归还");
    }
    --m_impl->active;
    m_impl->condition.notify_all();
}

std::size_t RuntimeActivity::Active() const
{
    std::lock_guard<bthread::Mutex> lock(m_impl->mutex);
    return m_impl->active;
}
std::size_t RuntimeActivity::Capacity() const noexcept
{
    return m_impl->capacity;
}

}  // namespace dcp::plugin

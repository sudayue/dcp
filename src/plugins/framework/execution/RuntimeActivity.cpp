
#include "RuntimeActivity.h"

#include <mutex>
#include <stdexcept>
#include <utility>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

namespace dcp::plugin {

struct RuntimeActivity::State
{
    explicit State(std::size_t value)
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
    : m_state(std::make_shared<State>(capacity))
{
}

RuntimeActivity::~RuntimeActivity() = default;

RuntimeActivity::Lease RuntimeActivity::Acquire(const std::function<bool()>& stopRequested)
{
    while (true) {
        // 外部停止查询在锁外执行，允许查询 Runtime/Gate 状态；不能在 gate 锁内重入。
        if (stopRequested && stopRequested()) {
            return {};
        }
        std::unique_lock<bthread::Mutex> lock(m_state->mutex);
        if (m_state->active < m_state->capacity) {
            ++m_state->active;
            return Lease(m_state);
        }
        m_state->condition.wait_for(lock, 10000);
    }
}

RuntimeActivity::Lease::Lease(std::shared_ptr<State> state) noexcept
    : m_state(std::move(state))
{
}

RuntimeActivity::Lease::~Lease()
{
    Reset();
}

RuntimeActivity::Lease& RuntimeActivity::Lease::operator=(Lease&& other) noexcept
{
    if (this != &other) {
        Reset();
        m_state = std::move(other.m_state);
    }
    return *this;
}

RuntimeActivity::Lease::operator bool() const noexcept
{
    return static_cast<bool>(m_state);
}

void RuntimeActivity::Lease::Reset() noexcept
{
    auto state = std::move(m_state);
    if (!state) {
        return;
    }
    std::lock_guard<bthread::Mutex> lock(state->mutex);
    --state->active;
    state->condition.notify_all();
}

std::size_t RuntimeActivity::Active() const
{
    std::lock_guard<bthread::Mutex> lock(m_state->mutex);
    return m_state->active;
}
std::size_t RuntimeActivity::Capacity() const noexcept
{
    return m_state->capacity;
}

}  // namespace dcp::plugin

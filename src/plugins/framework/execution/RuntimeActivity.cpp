
#include "RuntimeActivity.h"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <utility>

#include "infra/log/Log.h"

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
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::size_t capacity;
    std::size_t active = 0;
    std::shared_ptr<const std::function<void()>> released;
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
        std::unique_lock<std::mutex> lock(m_state->mutex);
        if (m_state->active < m_state->capacity) {
            ++m_state->active;
            return Lease(m_state);
        }
        m_state->condition.wait_for(lock, std::chrono::milliseconds(10));
    }
}

RuntimeActivity::Lease RuntimeActivity::TryAcquire()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (m_state->active == m_state->capacity) {
        return {};
    }
    ++m_state->active;
    return Lease(m_state);
}

void RuntimeActivity::SetReleased(std::function<void()> notify)
{
    auto released = std::make_shared<const std::function<void()>>(std::move(notify));
    std::shared_ptr<const std::function<void()>> previous;
    {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        previous = std::exchange(m_state->released, std::move(released));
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
    std::shared_ptr<const std::function<void()>> released;
    {
        std::lock_guard<std::mutex> lock(state->mutex);
        --state->active;
        released = state->released;
        state->condition.notify_all();
    }
    if (released && *released) {
        try {
            (*released)();
        } catch (...) {
            ERRLOG("活动额度归还通知异常，额度已归还");
        }
    }
}

std::size_t RuntimeActivity::Active() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->active;
}
std::size_t RuntimeActivity::Capacity() const noexcept
{
    return m_state->capacity;
}

}  // namespace dcp::plugin

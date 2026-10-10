#include "RuntimeDrain.h"

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <utility>

namespace dcp::plugin {

struct RuntimeDrain::State
{
    std::mutex mutex;
    std::condition_variable condition;
    std::size_t live = 0;
};

RuntimeDrain::RuntimeDrain()
    : m_state(std::make_shared<State>())
{
}

RuntimeDrain::Lease RuntimeDrain::Acquire()
{
    return Lease(m_state);
}

bool RuntimeDrain::WaitUntil(std::chrono::steady_clock::time_point deadline) const
{
    std::unique_lock<std::mutex> lock(m_state->mutex);
    return m_state->condition.wait_until(lock, deadline, [this] { return m_state->live == 0; });
}

RuntimeDrain::Lease::Lease(std::shared_ptr<State> state)
    : m_state(std::move(state))
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    ++m_state->live;
}

RuntimeDrain::Lease::~Lease()
{
    if (m_state) {
        std::lock_guard<std::mutex> lock(m_state->mutex);
        --m_state->live;
        m_state->condition.notify_all();
    }
}

}  // namespace dcp::plugin


#include "RuntimeAdmission.h"

#include <mutex>
#include <stdexcept>
#include <utility>

namespace dcp::plugin {
struct RuntimeAdmission::State
{
    std::mutex mutex;
    RuntimeAdmissionSnapshot snapshot;
    std::size_t maxSessions;
    std::size_t maxInputSize;
};
RuntimeAdmission::RuntimeAdmission(std::size_t maxSessions, std::size_t maxInputSize)
    : m_state(std::make_shared<State>())
{
    if (maxSessions == 0 || maxInputSize == 0) {
        throw std::invalid_argument("实例准入会话及输入容量必须为正数");
    }
    m_state->maxSessions = maxSessions;
    m_state->maxInputSize = maxInputSize;
}
std::shared_ptr<RuntimeAdmissionLease> RuntimeAdmission::AcquireSession(std::size_t bytes)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    auto& snapshot = m_state->snapshot;
    if (snapshot.stopping || snapshot.sessions >= m_state->maxSessions ||
        bytes > m_state->maxInputSize - snapshot.inputSize) {
        return {};
    }
    auto lease = std::shared_ptr<RuntimeAdmissionLease>(new RuntimeAdmissionLease(m_state, bytes, true));
    ++snapshot.sessions;
    snapshot.inputSize += bytes;
    lease->m_reserved = true;
    return lease;
}
std::shared_ptr<RuntimeAdmissionLease> RuntimeAdmission::AcquireInputs(std::size_t bytes)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    auto& snapshot = m_state->snapshot;
    if (snapshot.stopping || bytes > m_state->maxInputSize - snapshot.inputSize) {
        return {};
    }
    auto lease = std::shared_ptr<RuntimeAdmissionLease>(new RuntimeAdmissionLease(m_state, bytes, false));
    snapshot.inputSize += bytes;
    lease->m_reserved = true;
    return lease;
}
void RuntimeAdmission::Close()
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->snapshot.stopping = true;
}
RuntimeAdmissionSnapshot RuntimeAdmission::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->snapshot;
}
std::size_t RuntimeAdmission::MaxSessions() const noexcept
{
    return m_state->maxSessions;
}
RuntimeAdmissionLease::RuntimeAdmissionLease(
    std::shared_ptr<RuntimeAdmission::State> state, std::size_t bytes, bool session
)
    : m_state(std::move(state))
    , m_size(bytes)
    , m_session(session)
{
}
RuntimeAdmissionLease::~RuntimeAdmissionLease()
{
    if (!m_reserved) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->snapshot.inputSize -= m_size;
    if (m_session) {
        --m_state->snapshot.sessions;
    }
}
std::shared_ptr<RuntimeAdmissionLease> RuntimeAdmissionLease::SplitInputs(std::size_t bytes)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (bytes > m_size) {
        throw std::invalid_argument("转交输入长度超过当前租约");
    }
    auto lease = std::shared_ptr<RuntimeAdmissionLease>(new RuntimeAdmissionLease(m_state, bytes, false));
    lease->m_reserved = true;
    m_size -= bytes;
    return lease;
}
}  // namespace dcp::plugin

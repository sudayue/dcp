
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
    std::size_t maxInputBytes;
};
RuntimeAdmission::RuntimeAdmission(std::size_t maxSessions, std::size_t maxInputBytes)
    : m_state(std::make_shared<State>())
{
    if (maxSessions == 0 || maxInputBytes == 0) {
        throw std::invalid_argument("实例准入会话及输入容量必须为正数");
    }
    m_state->maxSessions = maxSessions;
    m_state->maxInputBytes = maxInputBytes;
}
std::shared_ptr<RuntimeAdmissionLease> RuntimeAdmission::AcquireSession(std::size_t bytes)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    auto& snapshot = m_state->snapshot;
    if (snapshot.stopping || snapshot.sessions >= m_state->maxSessions ||
        bytes > m_state->maxInputBytes - snapshot.inputBytes) {
        return {};
    }
    auto lease = std::shared_ptr<RuntimeAdmissionLease>(new RuntimeAdmissionLease(m_state, bytes, true));
    ++snapshot.sessions;
    snapshot.inputBytes += bytes;
    lease->m_reserved = true;
    return lease;
}
std::shared_ptr<RuntimeAdmissionLease> RuntimeAdmission::AcquireInputs(std::size_t bytes)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    auto& snapshot = m_state->snapshot;
    if (snapshot.stopping || bytes > m_state->maxInputBytes - snapshot.inputBytes) {
        return {};
    }
    auto lease = std::shared_ptr<RuntimeAdmissionLease>(new RuntimeAdmissionLease(m_state, bytes, false));
    snapshot.inputBytes += bytes;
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
    , m_bytes(bytes)
    , m_session(session)
{
}
RuntimeAdmissionLease::~RuntimeAdmissionLease()
{
    if (!m_reserved) {
        return;
    }
    std::lock_guard<std::mutex> lock(m_state->mutex);
    m_state->snapshot.inputBytes -= m_bytes;
    if (m_session) {
        --m_state->snapshot.sessions;
    }
}
}  // namespace dcp::plugin

#include "MemoryBudget.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <utility>

namespace dcp::memory {
struct MemoryLease::State
{
    explicit State(std::size_t limit, std::size_t protectedBytes)
        : snapshot{limit, protectedBytes, 0, 0, 0, 0}
    {
    }
    bool Reserve(std::size_t bytes, MemoryPriority priority)
    {
        if (bytes > snapshot.limit - snapshot.usedBytes ||
            (priority == MemoryPriority::kNormal &&
             bytes > snapshot.limit - snapshot.protectedBytes - snapshot.normalBytes)) {
            ++snapshot.rejectedRequests;
            return false;
        }
        snapshot.usedBytes += bytes;
        if (priority == MemoryPriority::kNormal) {
            snapshot.normalBytes += bytes;
        }
        snapshot.peakBytes = std::max(snapshot.peakBytes, snapshot.usedBytes);
        return true;
    }
    void Release(std::size_t bytes, MemoryPriority priority)
    {
        snapshot.usedBytes -= bytes;
        if (priority == MemoryPriority::kNormal) {
            snapshot.normalBytes -= bytes;
        }
    }
    mutable std::mutex mutex;
    MemorySnapshot snapshot;
};
MemoryLease::MemoryLease(std::shared_ptr<State> state, std::size_t bytes, MemoryPriority priority)
    : m_state(std::move(state))
    , m_bytes(bytes)
    , m_priority(priority)
{
}
MemoryLease::MemoryLease(MemoryLease&& other) noexcept
    : m_state(std::move(other.m_state))
    , m_bytes(std::exchange(other.m_bytes, 0))
    , m_priority(other.m_priority)
{
}
MemoryLease& MemoryLease::operator=(MemoryLease&& other) noexcept
{
    if (this != &other) {
        Reset();
        m_state = std::move(other.m_state);
        m_bytes = std::exchange(other.m_bytes, 0);
        m_priority = other.m_priority;
    }
    return *this;
}
MemoryLease::~MemoryLease()
{
    Reset();
}
void MemoryLease::Reset() noexcept
{
    auto state = std::move(m_state);
    if (state) {
        std::lock_guard<std::mutex> lock(state->mutex);
        state->Release(std::exchange(m_bytes, 0), m_priority);
    }
}
bool MemoryLease::Resize(std::size_t bytes)
{
    if (!m_state) {
        return bytes == 0;
    }
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (bytes > m_bytes) {
        if (!m_state->Reserve(bytes - m_bytes, m_priority)) {
            return false;
        }
    } else {
        m_state->Release(m_bytes - bytes, m_priority);
    }
    m_bytes = bytes;
    return true;
}
MemoryLease MemoryLease::Split(std::size_t bytes)
{
    if (!m_state || bytes > m_bytes) {
        throw std::invalid_argument("拆分内存预留超过已有额度");
    }
    m_bytes -= bytes;
    return MemoryLease(m_state, bytes, m_priority);
}
bool MemoryLease::Merge(MemoryLease&& other)
{
    if (this == &other) {
        return true;
    }
    if (!other.m_state) {
        return true;
    }
    if (!m_state) {
        *this = std::move(other);
        return true;
    }
    if (m_state != other.m_state || m_priority != other.m_priority ||
        other.m_bytes > std::numeric_limits<std::size_t>::max() - m_bytes) {
        return false;
    }
    m_bytes += std::exchange(other.m_bytes, 0);
    other.m_state.reset();
    return true;
}
MemoryBudget::MemoryBudget(std::size_t limit, std::size_t protectedBytes)
{
    if (limit == 0 || protectedBytes > limit) {
        throw std::invalid_argument("受管内存总额必须为正，保底不得超过总额");
    }
    m_state = std::make_shared<MemoryLease::State>(limit, protectedBytes);
}
std::optional<MemoryLease> MemoryBudget::TryAcquire(std::size_t bytes, MemoryPriority priority)
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    if (!m_state->Reserve(bytes, priority)) {
        return std::nullopt;
    }
    return MemoryLease(m_state, bytes, priority);
}
MemorySnapshot MemoryBudget::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_state->mutex);
    return m_state->snapshot;
}
std::size_t MemoryBudget::Limit() const noexcept
{
    return m_state->snapshot.limit;
}
bool MemoryBudget::Owns(const MemoryLease& lease) const noexcept
{
    return m_state == lease.m_state;
}
}  // namespace dcp::memory

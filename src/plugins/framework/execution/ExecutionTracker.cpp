
#include "ExecutionTracker.h"

#include <algorithm>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <utility>

#include "infra/log/Log.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionPhase;
using execution_contract::ExecutionProgress;
using execution_contract::ExecutionState;

struct ExecutionTracker::Impl
{
    explicit Impl(std::size_t limit)
        : capacity(limit)
    {
        if (capacity == 0) {
            throw std::invalid_argument("执行状态记录容量必须为正数");
        }
    }
    std::size_t capacity;
    mutable std::mutex mutex;
    std::unordered_map<std::string, ExecutionState> records;
    std::unordered_map<std::string, std::weak_ptr<ExecutionExitLease>> leases;
    std::function<void(ExecutionState, const std::string&)> reporter;
};

ExecutionTracker::ExecutionTracker(std::size_t capacity)
    : m_impl(std::make_unique<Impl>(capacity))
{
}
ExecutionTracker::~ExecutionTracker() = default;

ExecutionTrackerSnapshot ExecutionTracker::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    ExecutionTrackerSnapshot snapshot;
    for (const auto& [id, state] : m_impl->records) {
        static_cast<void>(id);
        switch (state.phase) {
            case ExecutionPhase::kAccepted:
                ++snapshot.accepted;
                if (state.terminalCode) {
                    ++snapshot.unknownExits;
                }
                break;
            case ExecutionPhase::kReturned:
                ++snapshot.returned;
                break;
            case ExecutionPhase::kDrained:
                ++snapshot.drained;
                break;
        }
    }
    return snapshot;
}

std::shared_ptr<ExecutionExitLease> ExecutionTracker::Admit(
    std::string taskId, std::string rootTaskId, std::string nodeInstanceId
)
{
    auto lease = std::shared_ptr<ExecutionExitLease>(
        new ExecutionExitLease(shared_from_this(), taskId, std::move(rootTaskId), std::move(nodeInstanceId))
    );
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->records.size() >= m_impl->capacity) {
        const auto drained = std::find_if(m_impl->records.begin(), m_impl->records.end(), [](const auto& entry) {
            return entry.second.phase == ExecutionPhase::kDrained;
        });
        if (drained != m_impl->records.end()) {
            m_impl->leases.erase(drained->first);
            m_impl->records.erase(drained);
        }
    }
    if (m_impl->records.size() >= m_impl->capacity || m_impl->records.count(taskId) != 0) {
        // 失败租约不持有已登记scope，析构不能把重复scope标成已排空。
        lease->m_owner.reset();
        return {};
    }
    const auto recordId = taskId;
    m_impl->records.emplace(recordId, ExecutionState{taskId, ExecutionPhase::kAccepted, {}, {}, {}});
    try {
        m_impl->leases.emplace(recordId, lease);
    } catch (...) {
        lease->m_owner.reset();
        m_impl->records.erase(recordId);
        throw;
    }
    return lease;
}

std::shared_ptr<ExecutionExitLease> ExecutionTracker::Retain(const std::string& taskId) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    const auto lease = m_impl->leases.find(taskId);
    if (found == m_impl->records.end() || found->second.taskId != taskId || lease == m_impl->leases.end()) {
        return {};
    }
    return lease->second.lock();
}

bool ExecutionTracker::Cancel(const std::string& taskId, ExecutionCode reason)
{
    if (reason != ExecutionCode::kCancelled && reason != ExecutionCode::kTimeout &&
        reason != ExecutionCode::kStopping) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found == m_impl->records.end() || found->second.taskId != taskId) {
        return false;
    }
    if (found->second.phase != ExecutionPhase::kDrained && !found->second.stopReason) {
        found->second.stopReason = reason;
    }
    return true;
}

std::optional<ExecutionState> ExecutionTracker::Find(const std::string& taskId) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found == m_impl->records.end() || found->second.taskId != taskId) {
        return std::nullopt;
    }
    return found->second;
}

void ExecutionTracker::SetPhase(const std::string& taskId, ExecutionPhase phase, const std::string& nodeInstanceId)
{
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found == m_impl->records.end() || found->second.taskId != taskId || found->second.phase >= phase) {
        return;
    }
    found->second.phase = phase;
    if (phase == ExecutionPhase::kDrained && m_impl->reporter) {
        const auto report = m_impl->reporter;
        auto state = found->second;
        lock.unlock();
        report(std::move(state), nodeInstanceId);
    }
}

void ExecutionTracker::SetExitReporter(std::function<void(ExecutionState, const std::string&)> reporter)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->reporter = std::move(reporter);
}

ExecutionCode ExecutionTracker::Complete(const std::string& taskId, ExecutionCode code)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found == m_impl->records.end() || found->second.taskId != taskId) {
        return code;
    }
    if (!found->second.terminalCode) {
        found->second.terminalCode = found->second.stopReason.value_or(code);
    }
    return found->second.terminalCode.value_or(code);
}

void ExecutionTracker::Progress(const std::string& taskId, ExecutionProgress progress)
{
    if (!execution_contract::IsValidExecutionProgress(progress)) {
        throw std::invalid_argument("进度阶段或完成数超过有界合同");
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found != m_impl->records.end() && found->second.taskId == taskId && !found->second.terminalCode) {
        std::uint64_t revision = 0;
        const auto& previous = found->second.progress;
        if (previous) {
            revision = previous->revision;
        }
        if (revision == std::numeric_limits<std::uint64_t>::max()) {
            throw std::overflow_error("执行进度版本已耗尽");
        }
        progress.revision = revision + 1;
        found->second.progress = std::move(progress);
    }
}

ExecutionExitLease::ExecutionExitLease(
    std::shared_ptr<ExecutionTracker> owner, std::string taskId, std::string rootTaskId, std::string nodeInstanceId
)
    : m_owner(std::move(owner))
    , m_taskId(std::move(taskId))
    , m_rootTaskId(std::move(rootTaskId))
    , m_nodeInstanceId(std::move(nodeInstanceId))
{
}
ExecutionExitLease::~ExecutionExitLease()
{
    if (m_owner) {
        try {
            m_owner->SetPhase(m_taskId, ExecutionPhase::kDrained, m_nodeInstanceId);
        } catch (...) {
            ERRLOG("退出报告失败，准确状态仍可查询");
        }
    }
}
void ExecutionExitLease::Returned()
{
    m_owner->SetPhase(m_taskId, ExecutionPhase::kReturned);
}
ExecutionCode ExecutionExitLease::Complete(ExecutionCode code)
{
    return m_owner->Complete(m_taskId, code);
}
bool ExecutionExitLease::StopRequested() const
{
    const auto state = m_owner->Find(m_taskId);
    return state && state->stopReason.has_value();
}
void ExecutionExitLease::Progress(ExecutionProgress progress)
{
    m_owner->Progress(m_taskId, std::move(progress));
}

}  // namespace dcp::plugin

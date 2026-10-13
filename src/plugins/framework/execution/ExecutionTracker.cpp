
#include "ExecutionTracker.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "infra/log/Log.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionPhase;
using execution_contract::ExecutionProgress;
using execution_contract::ExecutionState;

struct ExecutionTracker::Impl
{
    struct Record
    {
        ExecutionState execution;
        std::string nodeInstanceId;
        bool awaitingReport = false;
        bool reporting = false;

        bool CanReclaim() const { return execution.phase == ExecutionPhase::kDrained && !awaitingReport; }
    };
    explicit Impl(std::size_t limit)
        : capacity(limit)
    {
        if (capacity == 0) {
            throw std::invalid_argument("执行状态记录容量必须为正数");
        }
    }
    std::size_t capacity;
    mutable std::mutex mutex;
    std::condition_variable condition;
    std::unordered_map<std::string, Record> records;
    std::unordered_map<std::string, std::weak_ptr<ExecutionExitLease>> leases;
    std::function<bool(ExecutionState, const std::string&)> reporter;
    std::thread reporterThread;
    bool stopping = false;
};

ExecutionTracker::ExecutionTracker(std::size_t capacity)
    : m_impl(std::make_unique<Impl>(capacity))
{
}
ExecutionTracker::~ExecutionTracker()
{
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        m_impl->stopping = true;
        m_impl->condition.notify_all();
    }
    if (m_impl->reporterThread.joinable()) {
        m_impl->reporterThread.join();
    }
}

ExecutionTrackerSnapshot ExecutionTracker::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    ExecutionTrackerSnapshot snapshot;
    for (const auto& [id, record] : m_impl->records) {
        static_cast<void>(id);
        const auto& state = record.execution;
        snapshot.pendingReports += record.awaitingReport ? 1 : 0;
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
    if (m_impl->records.count(taskId) != 0) {
        lease->m_owner.reset();
        return {};
    }
    if (m_impl->records.size() >= m_impl->capacity) {
        const auto drained = std::find_if(m_impl->records.begin(), m_impl->records.end(), [](const auto& entry) {
            return entry.second.CanReclaim();
        });
        if (drained != m_impl->records.end()) {
            m_impl->leases.erase(drained->first);
            m_impl->records.erase(drained);
        }
    }
    if (m_impl->records.size() >= m_impl->capacity) {
        // 失败租约不持有已登记scope，析构不能把重复scope标成已排空。
        lease->m_owner.reset();
        return {};
    }
    const auto recordId = taskId;
    try {
        m_impl->records.emplace(
            recordId,
            Impl::Record{ExecutionState{taskId, ExecutionPhase::kAccepted, {}, {}, {}}, lease->NodeInstanceId()}
        );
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
    if (found == m_impl->records.end() || lease == m_impl->leases.end()) {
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
    if (found == m_impl->records.end()) {
        return false;
    }
    auto& state = found->second.execution;
    if (state.phase != ExecutionPhase::kDrained && !state.stopReason) {
        state.stopReason = reason;
    }
    return true;
}

std::optional<ExecutionState> ExecutionTracker::Find(const std::string& taskId) const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found == m_impl->records.end()) {
        return std::nullopt;
    }
    return found->second.execution;
}

void ExecutionTracker::SetPhase(const std::string& taskId, ExecutionPhase phase)
{
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found == m_impl->records.end() || found->second.execution.phase >= phase) {
        return;
    }
    found->second.execution.phase = phase;
    m_impl->condition.notify_all();
    if (phase == ExecutionPhase::kDrained && m_impl->reporter) {
        found->second.awaitingReport = true;
        lock.unlock();
        ReportExit(taskId);
    }
}

void ExecutionTracker::SetExitReporter(std::function<bool(ExecutionState, const std::string&)> reporter)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if ((reporter && !m_impl->records.empty()) ||
        std::any_of(m_impl->records.begin(), m_impl->records.end(), [](const auto& entry) {
            return !entry.second.CanReclaim();
        })) {
        throw std::logic_error("退出报告端口只能在准入前装配或确认排空后撤销");
    }
    m_impl->reporter = std::move(reporter);
    if (m_impl->reporter && !m_impl->reporterThread.joinable()) {
        try {
            m_impl->reporterThread = std::thread([this] { RetryReports(); });
        } catch (...) {
            m_impl->reporter = {};
            throw;
        }
    }
}

void ExecutionTracker::ReportExit(const std::string& taskId) noexcept
{
    try {
        ExecutionState state;
        std::string nodeInstanceId;
        std::function<bool(ExecutionState, const std::string&)> report;
        {
            std::lock_guard<std::mutex> lock(m_impl->mutex);
            const auto found = m_impl->records.find(taskId);
            if (found == m_impl->records.end() || !found->second.awaitingReport || found->second.reporting) {
                return;
            }
            state = found->second.execution;
            nodeInstanceId = found->second.nodeInstanceId;
            report = m_impl->reporter;
            found->second.reporting = true;
        }
        bool acknowledged = false;
        try {
            acknowledged = report(std::move(state), nodeInstanceId);
        } catch (...) {
            WARNLOG("退出报告异常，保留事实等待后台重试");
        }
        // 捕获副本先销毁，再公布确认；停止不能越过报告端口捕获的实际尾部。
        report = {};
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        auto& record = m_impl->records.at(taskId);
        record.reporting = false;
        record.awaitingReport = !acknowledged;
        m_impl->condition.notify_all();
    } catch (...) {
        ERRLOG("退出报告准备异常，账本保留未确认事实");
    }
}

void ExecutionTracker::RetryReports() noexcept
{
    while (true) {
        try {
            std::vector<std::string> pending;
            {
                std::unique_lock<std::mutex> lock(m_impl->mutex);
                if (m_impl->condition.wait_for(lock, std::chrono::milliseconds(100), [this] {
                        return m_impl->stopping;
                    })) {
                    return;
                }
                for (const auto& [taskId, record] : m_impl->records) {
                    if (record.awaitingReport && !record.reporting) {
                        pending.push_back(taskId);
                    }
                }
            }
            for (const auto& taskId : pending) {
                {
                    std::lock_guard<std::mutex> lock(m_impl->mutex);
                    if (m_impl->stopping) {
                        return;
                    }
                }
                ReportExit(taskId);
            }
        } catch (...) {
            ERRLOG("退出报告重试准备异常，保留账本");
        }
    }
}

bool ExecutionTracker::WaitReportsDrained(std::chrono::steady_clock::time_point deadline) const
{
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    const auto drained = [this] {
        return std::all_of(m_impl->records.begin(), m_impl->records.end(), [](const auto& entry) {
            return entry.second.CanReclaim();
        });
    };
    if (!drained()) {
        std::size_t reported = 0;
        for (const auto& [taskId, record] : m_impl->records) {
            if (record.CanReclaim() || reported == 8) {
                continue;
            }
            WARNLOG(
                "等待执行退出报告：task_id=%s phase=%d awaiting_report=%d reporting=%d node=%s", taskId.c_str(),
                static_cast<int>(record.execution.phase), record.awaitingReport, record.reporting,
                record.nodeInstanceId.c_str()
            );
            ++reported;
        }
    }
    if (m_impl->condition.wait_until(lock, deadline, drained)) {
        return true;
    }
    std::size_t reported = 0;
    for (const auto& [taskId, record] : m_impl->records) {
        if (record.CanReclaim() || reported == 8) {
            continue;
        }
        WARNLOG(
            "执行退出报告未确认：task_id=%s phase=%d awaiting_report=%d reporting=%d node=%s", taskId.c_str(),
            static_cast<int>(record.execution.phase), record.awaitingReport, record.reporting,
            record.nodeInstanceId.c_str()
        );
        ++reported;
    }
    return false;
}

ExecutionCode ExecutionTracker::Complete(const std::string& taskId, ExecutionCode code)
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found == m_impl->records.end()) {
        return code;
    }
    auto& state = found->second.execution;
    if (!state.terminalCode) {
        state.terminalCode = state.stopReason.value_or(code);
    }
    return state.terminalCode.value_or(code);
}

void ExecutionTracker::Progress(const std::string& taskId, ExecutionProgress progress)
{
    if (!execution_contract::IsValidExecutionProgress(progress)) {
        throw std::invalid_argument("进度阶段或完成数超过有界合同");
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    const auto found = m_impl->records.find(taskId);
    if (found != m_impl->records.end() && !found->second.execution.terminalCode) {
        std::uint64_t revision = 0;
        const auto& previous = found->second.execution.progress;
        if (previous) {
            revision = previous->revision;
        }
        if (revision == std::numeric_limits<std::uint64_t>::max()) {
            throw std::overflow_error("执行进度版本已耗尽");
        }
        progress.revision = revision + 1;
        found->second.execution.progress = std::move(progress);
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
            m_owner->SetPhase(m_taskId, ExecutionPhase::kDrained);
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

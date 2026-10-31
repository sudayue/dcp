
#include "ExecutionTracker.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>
#include <vector>

#include "contracts/ExecutionState.h"
#include "infra/log/Log.h"

namespace dcp::plugin {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionPhase;
using execution_contract::ExecutionProgress;
using execution_contract::ExecutionState;

bool ExecutionTracker::Record::CanReclaim() const
{
    return execution.phase == ExecutionPhase::kDrained && !awaitingReport;
}

ExecutionTracker::ExecutionTracker(std::size_t capacity)
    : m_capacity(capacity)
{
    if (m_capacity == 0) {
        throw std::invalid_argument("执行状态记录容量必须为正数");
    }
}
ExecutionTracker::~ExecutionTracker()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
        m_condition.notify_all();
    }
    if (m_reporterThread.joinable()) {
        m_reporterThread.join();
    }
}

ExecutionTrackerSnapshot ExecutionTracker::Snapshot() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    ExecutionTrackerSnapshot snapshot;
    for (const auto& [id, record] : m_records) {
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

std::shared_ptr<ExecutionExitLease> ExecutionTracker::Admit(std::string taskId, std::string nodeInstanceId)
{
    auto lease = std::shared_ptr<ExecutionExitLease>(new ExecutionExitLease(shared_from_this(), taskId));
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_records.count(taskId) != 0) {
        lease->m_owner.reset();
        return {};
    }
    if (m_records.size() >= m_capacity) {
        const auto drained = std::find_if(m_records.begin(), m_records.end(), [](const auto& entry) {
            return entry.second.CanReclaim();
        });
        if (drained != m_records.end()) {
            m_records.erase(drained);
        }
    }
    if (m_records.size() >= m_capacity) {
        // 失败租约不持有已登记任务，析构不能把重复任务标成已排空。
        lease->m_owner.reset();
        return {};
    }
    try {
        m_records.emplace(
            taskId, Record{ExecutionState{taskId, ExecutionPhase::kAccepted, {}, {}, {}}, std::move(nodeInstanceId)}
        );
    } catch (...) {
        lease->m_owner.reset();
        throw;
    }
    return lease;
}

bool ExecutionTracker::Cancel(const std::string& taskId, ExecutionCode reason)
{
    if (reason != ExecutionCode::kCancelled && reason != ExecutionCode::kTimeout &&
        reason != ExecutionCode::kStopping) {
        return false;
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto found = m_records.find(taskId);
    if (found == m_records.end()) {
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
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto found = m_records.find(taskId);
    if (found == m_records.end()) {
        return std::nullopt;
    }
    return found->second.execution;
}

void ExecutionTracker::SetPhase(const std::string& taskId, ExecutionPhase phase)
{
    std::unique_lock<std::mutex> lock(m_mutex);
    const auto found = m_records.find(taskId);
    if (found == m_records.end() || found->second.execution.phase >= phase) {
        return;
    }
    found->second.execution.phase = phase;
    if (phase == ExecutionPhase::kDrained && m_reporter) {
        found->second.awaitingReport = true;
        ++m_pendingReports;
        m_condition.notify_all();
        lock.unlock();
        ReportExit(taskId);
    } else {
        m_condition.notify_all();
    }
}

void ExecutionTracker::SetExitReporter(std::function<bool(ExecutionState, const std::string&)> reporter)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if ((reporter && !m_records.empty()) ||
        std::any_of(m_records.begin(), m_records.end(), [](const auto& entry) { return !entry.second.CanReclaim(); })) {
        throw std::logic_error("退出报告端口只能在准入前装配或确认排空后撤销");
    }
    // 旧捕获随参数在解锁后析构，允许资源释放时重新查询账本。
    m_reporter.swap(reporter);
    if (m_reporter && !m_reporterThread.joinable()) {
        try {
            m_reporterThread = std::thread([this] { RetryReports(); });
        } catch (...) {
            m_reporter.swap(reporter);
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
            std::lock_guard<std::mutex> lock(m_mutex);
            const auto found = m_records.find(taskId);
            if (found == m_records.end() || !found->second.awaitingReport || found->second.reporting) {
                return;
            }
            state = found->second.execution;
            nodeInstanceId = found->second.nodeInstanceId;
            report = m_reporter;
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
        std::lock_guard<std::mutex> lock(m_mutex);
        auto& record = m_records.at(taskId);
        record.reporting = false;
        if (acknowledged) {
            record.awaitingReport = false;
            --m_pendingReports;
        }
        m_condition.notify_all();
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
                std::unique_lock<std::mutex> lock(m_mutex);
                // 已确认历史保留供查询；没有待确认事实时不周期扫描整张账本。
                m_condition.wait(lock, [this] { return m_stopping || m_pendingReports != 0; });
                if (m_stopping) {
                    return;
                }
                m_condition.wait_for(lock, std::chrono::milliseconds(100), [this] {
                    return m_stopping || m_pendingReports == 0;
                });
                if (m_stopping) {
                    return;
                }
                if (m_pendingReports == 0) {
                    continue;
                }
                for (const auto& [taskId, record] : m_records) {
                    if (record.awaitingReport && !record.reporting) {
                        pending.push_back(taskId);
                    }
                }
            }
            for (const auto& taskId : pending) {
                {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    if (m_stopping) {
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
    std::unique_lock<std::mutex> lock(m_mutex);
    const auto drained = [this] {
        return std::all_of(m_records.begin(), m_records.end(), [](const auto& entry) {
            return entry.second.CanReclaim();
        });
    };
    if (drained()) {
        return true;
    }
    std::size_t reported = 0;
    for (const auto& [taskId, record] : m_records) {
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
    if (m_condition.wait_until(lock, deadline, drained)) {
        return true;
    }
    reported = 0;
    for (const auto& [taskId, record] : m_records) {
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
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto found = m_records.find(taskId);
    if (found == m_records.end()) {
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
    std::lock_guard<std::mutex> lock(m_mutex);
    const auto found = m_records.find(taskId);
    if (found == m_records.end() || found->second.execution.terminalCode) {
        return;
    }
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

ExecutionExitLease::ExecutionExitLease(std::shared_ptr<ExecutionTracker> owner, std::string taskId)
    : m_owner(std::move(owner))
    , m_taskId(std::move(taskId))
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

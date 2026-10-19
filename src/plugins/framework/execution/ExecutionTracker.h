/** @brief 混合宿主共享的准确任务状态；退出租约独立于 Runtime 对象。 */
#ifndef DCP_PLUGINS_FRAMEWORK_EXECUTION_EXECUTION_TRACKER_H
#define DCP_PLUGINS_FRAMEWORK_EXECUTION_EXECUTION_TRACKER_H

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>

#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"

namespace dcp::plugin {

class ExecutionTracker;
struct ExecutionTrackerSnapshot
{
    std::size_t accepted = 0;
    std::size_t returned = 0;
    std::size_t drained = 0;
    /// 逻辑结果已交付，但业务返回尚未确认。
    std::size_t unknownExits = 0;
    /// 本机已排空、上游尚未接管的退出事实。
    std::size_t pendingReports = 0;
};

/** @brief 放在请求资源之前声明、最后析构；不反向拥有Runtime或App。 */
class ExecutionExitLease final
{
public:
    ~ExecutionExitLease();
    void Returned();
    /** @brief 借用本租约已经固定的准确任务身份。 */
    const std::string& TaskId() const noexcept { return m_taskId; }
    const std::string& NodeInstanceId() const noexcept { return m_nodeInstanceId; }
    /** @brief 唯一最终提交边界；已有取消事实在同一锁内胜出，返回实际提交的结果。 */
    execution_contract::ExecutionCode Complete(execution_contract::ExecutionCode code);
    bool StopRequested() const;
    /** @brief 接管作者上下文已接纳的进度；账本维护终态和单调版本。 */
    void Progress(execution_contract::ExecutionProgress progress);

private:
    friend class ExecutionTracker;
    ExecutionExitLease(std::shared_ptr<ExecutionTracker> owner, std::string taskId, std::string nodeInstanceId);
    std::shared_ptr<ExecutionTracker> m_owner;
    std::string m_taskId;
    std::string m_nodeInstanceId;
};

class ExecutionTracker final : public std::enable_shared_from_this<ExecutionTracker>
{
public:
    explicit ExecutionTracker(std::size_t capacity = 65536);
    ~ExecutionTracker();
    ExecutionTracker(const ExecutionTracker&) = delete;
    ExecutionTracker& operator=(const ExecutionTracker&) = delete;
    ExecutionTracker(ExecutionTracker&&) = delete;
    ExecutionTracker& operator=(ExecutionTracker&&) = delete;
    /** @brief 准入准确任务且只准入一次；容量满或重复返回空，不覆盖旧记录。 */
    std::shared_ptr<ExecutionExitLease> Admit(std::string taskId, std::string nodeInstanceId = {});
    bool Cancel(const std::string& taskId, execution_contract::ExecutionCode reason);
    std::optional<execution_contract::ExecutionState> Find(const std::string& taskId) const;
    ExecutionTrackerSnapshot Snapshot() const;
    /** @brief 准入前装配锁外的退出报告；true 表示上游接管事实，失败由账本保留并后台重试。
     * 排空后可撤销端口；端口及其借用必须覆盖 WaitReportsDrained 成功返回。
     * 回调须有界返回，可查询账本，不得在回调内等待自身报告排空或销毁所属宿主。
     */
    void SetExitReporter(std::function<bool(execution_contract::ExecutionState, const std::string&)> reporter);
    /** @brief 在整代绝对期限内等待全部执行真实退出且事实被上游接管；Returned 或未知均不满足等待。 */
    bool WaitReportsDrained(std::chrono::steady_clock::time_point deadline) const;

private:
    friend class ExecutionExitLease;
    struct Record
    {
        execution_contract::ExecutionState execution;
        std::string nodeInstanceId;
        bool awaitingReport = false;
        bool reporting = false;

        bool CanReclaim() const;
    };

    void SetPhase(const std::string& taskId, execution_contract::ExecutionPhase phase);
    void ReportExit(const std::string& taskId) noexcept;
    void RetryReports() noexcept;
    execution_contract::ExecutionCode Complete(const std::string& taskId, execution_contract::ExecutionCode code);
    void Progress(const std::string& taskId, execution_contract::ExecutionProgress progress);
    std::size_t m_capacity;
    mutable std::mutex m_mutex;
    mutable std::condition_variable m_condition;
    std::unordered_map<std::string, Record> m_records;
    std::function<bool(execution_contract::ExecutionState, const std::string&)> m_reporter;
    std::thread m_reporterThread;
    bool m_stopping = false;
};

}  // namespace dcp::plugin
#endif  // DCP_PLUGINS_FRAMEWORK_EXECUTION_EXECUTION_TRACKER_H

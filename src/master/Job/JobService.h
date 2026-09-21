/**
 * @file JobService.h
 * @brief Master 同步与异步 Job 执行编排
 */

#ifndef DCP_MASTER_JOB_JOB_SERVICE_H
#define DCP_MASTER_JOB_JOB_SERVICE_H

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <string>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobExecutor.h"
#include "JobRegistry.h"
#include "Worker/WorkerService.h"
#include "JobOptions.h"

namespace dcp {

/** @brief 创建异步 Job 的结果 */
struct RouteJobStartResult
{
    JobStartCode code = JobStartCode::kInternalError;
    std::string message;
    std::string jobId;
};

using MasterJobRecord = JobRecord;
using JobIdGenerator = std::function<std::string()>;

/** @brief 仅供测试：直接驱动 JobService 的内部执行实现，绕过公开准入门禁 */
struct JobServiceTestAccess;

/**
 * @brief 编排同步计算、异步有界执行、状态投影与终态清理
 *
 * 公开入口只有 `Calculate`（同步）与 `StartJob`（异步），两者各自取得明确的准入凭证；
 * 内部执行实现为私有 `Execute`，不对外暴露，因此无法绕过生命周期与限流门禁。
 */
class JobService
{
public:
    JobService(JobRegistry& jobRegistry, WorkerService& workerService, JobExecutionPort executionPort,
               JobServiceOptions options = {}, JobIdGenerator jobIdGenerator = {});
    ~JobService();

    JobService(const JobService&) = delete;
    JobService& operator=(const JobService&) = delete;

    /** @brief 创建 Pending Job 并尝试提交到有界执行器 */
    RouteJobStartResult StartJob(const std::string& routeKey, const std::string& payloadJson);

    /**
     * @brief 同步计算入口：先取在途名额，再委派唯一执行实现
     * @return 闸门已关闭或名额已满时返回 kUnavailable，不进入执行
     */
    execution_contract::ExecutionOutcome Calculate(const execution_contract::ExecutionCommand& command);

    /** @brief 查询 Master 本地 Job 投影 */
    std::optional<MasterJobRecord> GetJob(const std::string& jobId);

    /** @brief 返回当前 Job 投影数量 */
    std::size_t JobCount() const;

    /**
     * @brief 幂等启动终态清理线程与有界 JobExecutor，并开放准入闸门
     */
    bool Start();

    /**
     * @brief 停止受理新工作，取消排队项，等待已承诺的工作退出
     *
     * 合同：① 关闭准入闸门（同步与异步均不再受理）→ ② 停止执行器（取消排队项并
     * join 运行中的异步任务）→ ③ 等待已 admitted 的同步计算退出，上限
     * `JobServiceOptions::stopDrainTimeout`；超时则记错并继续，**不强杀**。
     */
    void Stop();

    /** @brief 当前同步计算在途数，供容量指标与停机断言使用 */
    std::size_t InflightCalculationCount() const;

private:
    friend struct JobServiceTestAccess;

    enum class LifecycleState
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    /** @brief 同步计算准入结果 */
    enum class AdmissionResult
    {
        kAdmitted,
        kClosed,
        kFull,
    };

    /**
     * @brief 同步计算在途名额的 RAII 守卫；析构即归还，异常路径同样归还
     */
    class InflightGuard
    {
    public:
        explicit InflightGuard(JobService& service) : m_service(service) {}
        ~InflightGuard() { m_service.ReleaseCalculation(); }

        InflightGuard(const InflightGuard&) = delete;
        InflightGuard& operator=(const InflightGuard&) = delete;

    private:
        JobService& m_service;
    };

    /**
     * @brief 尝试取得一个同步计算在途名额
     *
     * “检查闸门开放且未满 + 增在途”在 `m_admissionMutex` 内一次完成，与 Stop 的
     * “关闭闸门 + 等待在途归零”共用**同一线性化点**，因此不存在“Stop 已返回但仍有
     * 新计算进入”的窗口（单靠一条 `if (accepting)` 无法保证）。
     */
    AdmissionResult TryAdmitCalculation();
    /** @brief 归还一个在途名额；归零时唤醒停机等待者 */
    void ReleaseCalculation();
    /** @brief 开放准入闸门（Start 成功后） */
    void OpenAdmission();
    /** @brief 关闭准入闸门（Stop 与未启动时）；幂等 */
    void CloseAdmission();
    /** @brief 读取准入闸门状态，供异步入口做快速预筛 */
    bool AdmissionOpen() const;
    /** @brief 等待同步在途归零，上限 `stopDrainTimeout`；超时记错而不强杀 */
    void WaitForInflightDrain();

    /**
     * @brief 唯一计算实现：校验→原子预留 Worker→单次执行→条件失效收敛
     *
     * 私有：同步调用经 `Calculate` 取得在途名额后进入，异步排队消费直接进入而
     * **不重复占用**同步入口名额（异步已由有界 JobExecutor 自行背压）。
     */
    execution_contract::ExecutionOutcome Execute(const execution_contract::ExecutionCommand& command);

    /** @brief 执行已受理异步 Job，并将 Execute 结果写入终态 */
    void ExecuteAsync(const std::string& jobId, const std::string& routeKey, const std::string& payloadJson);
    /** @brief 调用 Calculate port 并隔离所有异常 */
    execution_contract::ExecutionOutcome CallCalculateNoThrow(
        const WorkerDispatchTarget& target, const execution_contract::ExecutionCommand& command) const;
    /** @brief 清理达到保留期限或预算的终态 Job */
    void SweepJobs();
    static void* SweepRoutine(void* argument);

    JobRegistry& m_jobRegistry;
    WorkerService& m_workerService;
    JobExecutionPort m_executionPort;
    JobServiceOptions m_options;
    JobIdGenerator m_jobIdGenerator;
    JobExecutor m_executor;

    std::atomic<bool> m_running{false};
    /// 准入闸门与同步在途计数的**唯一真值源**：两者由同一把锁保护，不得分设原子量
    mutable std::mutex m_admissionMutex;
    std::condition_variable m_drainCondition;
    bool m_admissionOpen = false;
    std::size_t m_inflightCalculations = 0;
    LifecycleState m_lifecycleState = LifecycleState::kStopped;
    bthread_t m_sweepBthread{};
    bthread::Mutex m_lifecycleMutex;
    bthread::ConditionVariable m_lifecycleCondition;
    bthread::Mutex m_waitMutex;
    bthread::ConditionVariable m_waitCondition;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_SERVICE_H

/** @brief 拥有完整根调用的准备、接纳、等待、取消竞争及内存结果移交；真实执行退出独立跟踪。 */
#ifndef DCP_PLATFORM_JOB_JOB_SERVICE_H
#define DCP_PLATFORM_JOB_JOB_SERVICE_H

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "JobExecutor.h"
#include "JobOptions.h"
#include "JobRegistry.h"
#include "contracts/ExecutionCall.h"
#include "task/TaskCoordinator.h"

namespace dcp {
struct JobStartResult
{
    JobStartCode code = JobStartCode::kInternalError;
    std::string message;
    std::string jobId;
    std::string resultToken{};
};
using JobIdGenerator = std::function<std::string()>;

/** @brief 完整根调用的拥有型输入；调用期限由接收边界建立，不随排队或重试刷新。 */
struct RootInvocationRequest
{
    memory::MemoryLease inputMemory;
    std::string pluginId;
    PayloadEncoding inputEncoding = PayloadEncoding::kUnspecified;
    std::string inputData;
    JobTimePoint deadline;
    /// 可在锁外重复调用，捕获覆盖 InvokeRoot 返回；异常按调用失败处理。
    std::function<bool()> stopRequested;
    /// StartJob 接管或销毁输入后、等待前通知一次；只归还调用方的输入持有预算。
    std::function<void()> inputTransferred;
};

/** @brief 根调用失败分类；协议适配层负责状态码和文本编码映射。 */
enum class RootInvocationFailureCode
{
    kInvalidArgument,
    kNotFound,
    kUnavailable,
    kEncodingMismatch,
    kInternal,
    kCancelled,
    kExecution
};

/** @brief 根调用本次观察到的失败；不代表执行与通信已经退出。 */
struct RootInvocationFailure
{
    RootInvocationFailureCode code = RootInvocationFailureCode::kInternal;
    std::string message;
    /// 接纳前正常缺失；kExecution 必有非成功 Job，其余失败保留已接纳调用的身份与执行事实。
    std::optional<JobRecord> job;
};

/** @brief 完整校验成功才返回；正文及原内存预算移交消费者，Registry 不再保留正文。 */
struct RootInvocationSuccess
{
    JobRecord job;
    payload::Payload result;
};
using RootInvocationResult = std::variant<RootInvocationSuccess, RootInvocationFailure>;

class JobService
{
public:
    JobService(
        JobRegistry& jobs, TaskCoordinator& coordinator, NodeService& nodes, JobServiceOptions options = {},
        JobIdGenerator idGenerator = {}
    );
    ~JobService();
    JobService(const JobService&) = delete;
    JobService& operator=(const JobService&) = delete;
    /** @brief 在同一业务入口完成合同准备、接纳、等待、取消竞争及结果领取。
     * 同步返回业务结果或失败；超时、取消与返回不证明算法及传输已退出，不重放已交付输入。
     * 请求回调仅在锁外调用；接纳后的异常撤销根任务，保留已完成终态和真实尾部。
     */
    RootInvocationResult InvokeRoot(RootInvocationRequest request);
    /** @brief 预留输出与元数据后接纳拥有输入的任务；不重试执行，requestId 不表示幂等。
     * 精确合同的内部消费者使用此低层入口；公开根调用使用 InvokeRoot。
     */
    JobStartResult StartJob(PreparedRootCall prepared, memory::MemoryLease inputMemory = {});
    /** @brief 只读观察 Job 生命周期与结果；执行进度仍由 Task 维护，不在查询时回写。 */
    std::optional<JobRecord> GetJob(const std::string& jobId) const;
    /** @brief 按取消、超时或停止原因终止整树，保留已终态；未知 Job 返回空，实际退出另行收敛。 */
    std::optional<JobRecord> CancelJob(
        const std::string& jobId,
        execution_contract::ExecutionCode reason = execution_contract::ExecutionCode::kCancelled,
        std::string_view expectedToken = {}
    );
    /** @brief 有界等待完整结果交接后的逻辑终态；中断检查在锁外，等待失败不自动取消任务。 */
    JobWaitResult WaitForCompletion(
        const std::string& jobId, JobTimePoint deadline, const std::function<bool()>& stopRequested,
        std::string_view expectedToken = {}
    );
    JobResultReadResult GetResult(const std::string& jobId, std::string_view expectedToken = {});
    std::size_t JobCount() const;
    bool Start();
    /** @brief 节点目录或可用执行容量变化后合并唤醒待调度队列。 */
    void NotifyCapacityChanged();
    /** @brief 停止新增派发，锁外取消排队项；已在途任务由完成通知收敛。 */
    void Close();
    /** @brief 等待在途 RPC 和完成闭包排空；禁止从这些完成闭包内调用。 */
    void Stop();

private:
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kClosing,
        kClosed,
        kDraining
    };
    RootInvocationResult ReadRootResult(JobRecord record);
    bool Dispatch(const std::string& jobId, const std::string& resultToken, payload::Payload& input, TaskDone done);
    static void* SweepRoutine(void* argument);
    JobRegistry& m_jobRegistry;
    TaskCoordinator& m_coordinator;
    NodeService& m_nodes;
    JobServiceOptions m_options;
    JobIdGenerator m_jobIdGenerator;
    JobExecutor m_executor;
    mutable bthread::Mutex m_mutex;
    bthread::ConditionVariable m_condition;
    State m_state = State::kStopped;
    bthread_t m_sweepBthread{};
};
}  // namespace dcp

#endif  // DCP_PLATFORM_JOB_JOB_SERVICE_H

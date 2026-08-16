/**
 * @file MasterSession.h
 * @brief Worker 到 Master 的统一控制面会话
 *
 * MasterSession 收敛 Worker 与 Master 之间的全部南向通信：
 * - v2 RegisterWorker / Heartbeat / ReportPlugins 控制面 RPC
 * - 迁移窗口内的 legacy Snapshot / UnregisterWorker 兼容 RPC
 * - 有界、非阻塞、按 Job 合并的任务事件异步投递
 *
 * 本类取代原 Control/ 目录下分散的 MasterControlClient、RegistrationRecovery、
 * SnapshotState、SnapshotReporter 与 JobEventDispatcher，是 Worker 侧唯一的
 * Master 通信入口。
 *
 * @section lifecycle 生命周期
 *
 * 1. 构造：endpoint 与实例 ID 由固定配置确定（不触发网络请求），之后不可修改
 * 2. Start()：建立 Channel、完成 v2 Probe 注册、启动事件与控制面后台 bthread
 * 3. Publish()/NotifySnapshot()：仅入队/置位，绝不在调用方线程执行同步 RPC
 * 4. PrepareStop()：停止快照线程，事件线程转刷新模式，终态保留区开放
 * 5. Stop()：标记生产者完成 → 事件刷新 → 注销 → 事件线程 join
 *
 * PluginService/TaskService 的快照与事件通知由 WorkerApp 在服务构造期固定接线，
 * MasterSession 不在运行期装配或替换任何业务回调。
 *
 * @section threading 线程模型
 *
 * 后台上报与投递均由 bthread 承载；所有共享状态由单一 bthread::Mutex 保护，
 * RPC 调用一律在锁外执行。Stop() 幂等，析构兜底调用 Stop()。
 */

#ifndef DCP_WORKER_MASTER_MASTER_SESSION_H
#define DCP_WORKER_MASTER_MASTER_SESSION_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>
#include <bthread/bthread.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "Task/TaskTypes.h"
#include "master_control_v2.pb.h"
#include "worker_control.pb.h"

namespace dcp {

class PluginService;
class TaskService;

/**
 * @brief MasterSession 配置选项
 */
struct MasterSessionOptions
{
    std::string masterAddress;                           ///< Master 南向地址（如 "127.0.0.1:8711"）
    std::string workerEndpoint;                          ///< Worker 自身 endpoint（唯一标识，构造后不可修改）
    std::string workerInstanceId;                        ///< Worker 实例 ID；为空时构造期自动生成
    int maxConcurrency = 4;                              ///< 最大并发作业数
    std::chrono::milliseconds snapshotInterval{5000};    ///< 快照上报周期
    std::chrono::milliseconds eventFlushDeadline{3000};  ///< Stop 时事件刷新截止预算
    std::size_t eventQueueCapacity = 1024;               ///< 事件队列硬上限（按 Job 计，含停机保留区）
    /// 停机终态保留槽位：仅 PrepareStop 后对终态事件开放；0 时取 maxConcurrency。
    /// 须 ≥ maxTasks（WorkerApp 已按此归一化），构造期收敛到 < eventQueueCapacity
    std::size_t terminalEventReserve = 0;
    std::chrono::milliseconds eventRetryInterval{500};  ///< 事件失败重试间隔
    std::uint32_t maxEventRetries = 3;                  ///< 单事件最大重试次数
    int rpcTimeoutMs = 3000;                            ///< 控制面 RPC 超时（ms）
    /// 快照被 Master 永久拒绝（会话冲突、非法快照、端点被占用）时在上报线程锁外调用；
    /// 构造期固定且异常隔离，未设置时默认记录错误并请求进程退出（brpc::AskToQuit）
    std::function<void(const std::string&)> permanentFailureCallback;
};

/**
 * @class MasterSession
 * @brief Worker 到 Master 的统一控制面会话
 *
 * @section thread_safety 线程安全
 *
 * Publish() 可被任意线程并发调用；Start()/Stop() 由 WorkerApp 在生命周期锁下
 * 串行调用。后台 bthread 通过条件变量驱动，等待均可被 Stop() 唤醒。
 */
class MasterSession
{
public:
    /**
     * @brief 事件准入结果
     */
    enum class PublishAdmission
    {
        kAccepted,   ///< 已入队
        kCoalesced,  ///< 按 Job 合并（旧修订去重或被更新事件取代）
        kRejected,   ///< 被容量/生命周期规则拒绝（调用方可见，计入丢弃计数）
    };

    /**
     * @brief 创建会话并生成 Worker 实例 ID
     * @param options 会话配置；非法时长/容量在内部归一化为最小合法值
     */
    explicit MasterSession(MasterSessionOptions options);

    /**
     * @brief 析构会话，兜底调用 Stop()
     */
    ~MasterSession();

    /** @brief 禁止复制会话 */
    MasterSession(const MasterSession&) = delete;
    /** @brief 禁止复制赋值会话 */
    MasterSession& operator=(const MasterSession&) = delete;

    /**
     * @brief 建立到 Master 的连接并完成注册，启动后台上报线程
     *
     * 执行流程：
     * 1. 初始化 brpc Channel（baidu_std + 熔断 + 健康检查）
     * 2. v2 RegisterWorker RPC，记录 master_epoch
     * 3. 绑定 PluginService/TaskService 数据源（一次性会话绑定，不装配回调）
     * 4. 启动事件投递 bthread 与控制面上报 bthread
     *
     * @param plugins 必须比本会话长寿的 Plugin 业务入口
     * @param tasks 必须比本会话长寿的 Task 业务服务
     * @return true 注册成功且后台线程已启动；false 连接/注册失败或线程启动失败
     */
    bool Start(PluginService& plugins, TaskService& tasks);

    /**
     * @brief 非阻塞发布任务事件
     *
     * 仅入队（或按 Job 合并），绝不在调用方线程执行同步 RPC。
     * 准入规则（队列始终有界，在途事件计入容量）：
     * - 运行期：事件准入上限为 capacity - reserve；终态可驱逐最旧非终态
     * - PrepareStop 后：仅终态事件准入，可使用保留区槽位（≤ maxTasks 个停机终态必然可入队）
     * - Stop 后：一律拒绝
     * 同一 Job 的旧修订或终态后的非终态事件按合并规则去重。
     *
     * @param event 不可变任务事件
     * @return 准入结果；kRejected 时事件被丢弃并计数（不会静默）
     */
    PublishAdmission Publish(const WorkerTaskEvent& event);

    /**
     * @brief 进入停机准备阶段（幂等，并发安全）
     *
     * kRunning → kPreparingStop：停止控制面线程并 join，开放停机终态保留区。
     * 本阶段不消耗 flush 预算（预算在 Stop() 进入 kDraining 时才起算），
     * 事件线程不因超时退出。并发调用者等待快照 join 完成后返回。
     * WorkerApp 必须在 TaskService.Stop() 之前调用本方法，
     * 使活动任务终态经保留区可靠入队。
     */
    void PrepareStop();

    /**
     * @brief 按固定顺序停止会话（幂等，并发安全；首个调用者为停机 owner）
     *
     * 顺序：
     * 1. （若未调用）PrepareStop：停止控制面线程并 join
     * 2. kPreparingStop → kDraining：标记生产者完成，flush 预算起算
     *    （调用方已停止 TaskService 并发布终态事件）
     * 3. 在 eventFlushDeadline 预算内刷新事件队列；
     *    临时传输失败有限重试并保持顺序，重试耗尽或确定业务拒绝构成确定失败条件
     * 4. UnregisterWorker RPC
     * 5. 停止事件线程并 join，进入 kStopped
     * 并发调用者等待 owner 完成停机后返回。
     */
    void Stop();

    /** @brief 返回被拒绝/丢弃事件总数（线程安全拷贝，用于可观测性与测试） */
    std::uint64_t DroppedEventCount() const;

    /** @brief 返回当前 Worker 进程实例 ID（构造时确定，终生不变） */
    const std::string& InstanceId() const noexcept;

    /** @brief 返回最近一次 Master 确认的 epoch（线程安全拷贝） */
    std::string MasterEpoch() const;

    /**
     * @brief 非阻塞通知快照内容可能变化
     *
     * 供 Plugin/Task 业务侧的构造期固定回调调用；仅置位唤醒快照线程，
     * 绝不在调用方线程执行 RPC。停止后为安全空操作。
     */
    void NotifySnapshot();

    /** @brief 非阻塞标记逻辑 Plugin 集合已变化，并唤醒单在途报告线程 */
    void NotifyPluginsChanged();

private:
    /** @brief 判断任务状态是否为终态 */
    static bool IsTerminal(TaskExecutionState state);

    // ----- RPC 适配 -----

    /** @brief 初始化到 Master 的 brpc Channel 与 Stub */
    bool InitChannel();
    /** @brief v2 注册 RPC；传输失败时写入失败响应 */
    void CallRegisterWorkerV2(const dcp::master::v2::RegisterWorkerRequest& request,
                              dcp::master::v2::RegisterWorkerResponse* response);
    /** @brief v2 心跳 RPC；传输失败时 registered=false */
    void CallWorkerHeartbeat(const dcp::master::v2::WorkerHeartbeatRequest& request,
                             dcp::master::v2::WorkerHeartbeatResponse* response);
    /** @brief v2 完整 Plugin 集合报告 RPC */
    void CallReportPlugins(const dcp::master::v2::ReportPluginsRequest& request,
                           dcp::master::v2::ReportPluginsResponse* response);
    /** @brief 注销 RPC；传输失败时响应写入不可用业务码 */
    void CallUnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                              dcp::v1::UnregisterWorkerResponse* response);
    /** @brief 快照上报 RPC；传输失败时状态写入 UNAVAILABLE */
    void CallReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                  dcp::v1::ReportWorkerSnapshotResponse* response);
    /** @brief 事件上报 RPC；传输失败时状态写入 UNAVAILABLE */
    void CallReportJobEvent(const dcp::v1::ReportJobEventRequest& request, dcp::v1::ReportJobEventResponse* response,
                            std::chrono::milliseconds timeout);

    // ----- 控制面上报 -----

    /** @brief 控制面 bthread 静态入口 */
    static void* SnapshotRoutine(void* argument);
    /** @brief 心跳、Plugin 全量报告、legacy 快照与恢复注册状态机 */
    void RunSnapshotLoop();
    /** @brief 等待 duration 或被 Stop 唤醒 @return 是否已停止 */
    bool WaitSnapshotInterruptibly(std::chrono::milliseconds duration);
    /** @brief 在单一锁域内捕获可重放快照，内容变化时递增 revision */
    dcp::v1::ReportWorkerSnapshotRequest CaptureSnapshot();
    /** @brief 捕获当前完整逻辑 Plugin 集合并按 PluginKey 去重 */
    dcp::master::v2::ReportPluginsRequest CapturePluginReport() const;
    /** @brief dirty 时发送最新完整 Plugin 集合，同一时刻仅由快照线程调用 */
    bool ReportPluginsIfDirty();
    /** @brief 心跳发现会话丢失后通过 v2 Probe 注册恢复 */
    bool RecoverRegistration();
    /** @brief legacy Snapshot NOT_FOUND 后恢复 v2 注册并重放快照 */
    bool RecoverRegistrationAndReplay(const dcp::v1::ReportWorkerSnapshotRequest& request,
                                      const dcp::v1::ReportWorkerSnapshotResponse& response);
    /** @brief 在锁外发布 Master epoch 变化 */
    void UpdateMasterEpoch(const std::string& masterEpoch);
    /** @brief 在锁外发布永久失败（默认请求进程退出） */
    void PublishPermanentFailure(const std::string& message);

    // ----- 事件投递 -----

    /** @brief 事件 bthread 静态入口 */
    static void* EventRoutine(void* argument);
    /** @brief 出队、发送、重试与停机刷新状态机 */
    void RunEventLoop();
    /** @brief 按准入规则为新事件判定可否入队，必要时驱逐最旧非终态（持锁调用） */
    bool TryAdmitNoLock(bool incomingTerminal, bool stoppingPhase);
    /** @brief 从队列移除指定 Job（map + 顺序节点，持锁调用） */
    void RemoveFromQueueNoLock(const std::string& jobId);
    /** @brief 将内部事件转换为 Master RPC 请求 */
    dcp::v1::ReportJobEventRequest BuildEventRequest(const WorkerTaskEvent& event) const;

    /** @brief 会话生命周期阶段（取代分散的布尔状态，全部转换在 m_mutex 下完成） */
    enum class SessionPhase
    {
        kCreated,        ///< 已构造未启动
        kRunning,        ///< 已注册并运行
        kPreparingStop,  ///< 停机准备：快照线程已停/将停，仅终态准入，不消耗 flush 预算
        kDraining,       ///< 停机刷新：生产者已完成，flush 预算生效
        kStopped,        ///< 已停止（终态）
    };

    /** @brief 队列项：在途事件始终计入容量与合并模型 */
    struct PendingEvent
    {
        WorkerTaskEvent event;
        bool inFlight = false;  ///< RPC 在途（发送期间不回填、不重复占序）
    };

    MasterSessionOptions m_options;
    std::string m_instanceId;  ///< Worker 进程实例 ID（构造时生成）

    brpc::Channel m_channel;                                               ///< brpc 通道，线程安全
    std::unique_ptr<dcp::v1::MasterWorkerControlService_Stub> m_stub;      ///< RPC Stub，由 Channel 创建
    std::unique_ptr<dcp::master::v2::MasterControlService_Stub> m_v2Stub;  ///< v2 控制面 Stub

    PluginService* m_plugins = nullptr;  ///< 借用的 Plugin 业务入口
    TaskService* m_tasks = nullptr;      ///< 借用的 Task 业务服务

    mutable bthread::Mutex m_mutex;  ///< 保护以下全部共享状态
    bthread::ConditionVariable m_eventCondition;
    bthread::ConditionVariable m_snapshotCondition;
    bthread::ConditionVariable m_flushCondition;
    bthread::ConditionVariable m_phaseCondition;
    SessionPhase m_phase = SessionPhase::kCreated;
    bool m_snapshotJoined = false;  ///< 控制面线程已被 join（kPreparingStop 完成条件）
    bool m_registered = false;
    bool m_flushDone = false;
    bthread_t m_eventThread{};
    bthread_t m_snapshotThread{};
    std::chrono::steady_clock::time_point m_flushDeadline;
    std::string m_masterEpoch;  ///< 最近确认的 Master 进程标识

    // 事件队列（按 Job 合并，FIFO 顺序；在途事件保留在表内计入容量）
    std::unordered_map<std::string, PendingEvent> m_pendingByJob;
    std::deque<std::string> m_eventOrder;
    std::unordered_map<std::string, std::uint32_t> m_retryCountByJob;
    std::uint64_t m_coalescedEvents = 0;
    std::uint64_t m_droppedEvents = 0;

    // 控制面物化状态
    bool m_snapshotNotify = false;
    std::uint64_t m_revision = 0;
    std::string m_lastSnapshotFingerprint;  ///< revision 归零的快照序列化指纹
    bool m_pluginReportDirty = true;
    std::uint64_t m_pluginReportGeneration = 1;
    std::string m_lastPluginReportFingerprint;
};

}  // namespace dcp

#endif  // DCP_WORKER_MASTER_MASTER_SESSION_H

/**
 * @file service/MasterServiceImpl.h
 * @brief Master 统一服务实现头文件
 *
 * 同时支持北向 HTTP API 和南向 RPC API。作业分发委托给 JobDispatcher。
 *
 * @see dcp::v1::MasterHttpService
 * @see dcp::JobDispatcher
 */

#ifndef DCP_MASTER_MASTER_SERVICE_IMPL_H
#define DCP_MASTER_MASTER_SERVICE_IMPL_H

#include <memory>
#include <string>

#include "config/AppConfig.h"
#include "MasterHttp.pb.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginRuntime.h"
#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/DispatchChannelManager.h"
#include "service/JobDispatcher.h"
#include "executor/JobExecutor.h"
#include "service/WorkerRegistry.h"

namespace dcp {

extern const char* kRestfulMapping;

enum class RunMode {
    kStandalone,
    kDistributed
};

/**
 * @brief Master 服务初始化配置
 *
 * 替代原 gflags（--workers_list / --channel_* / --calculate_timeout_ms / --max_completed_jobs），
 * 由 main() 从 YAML 加载后传入。
 */
struct MasterInitConfig {
    std::string workersList = kWorkersListPath;
    ChannelConfig channel;
    int calculateTimeoutMs = kDefaultCalculateTimeoutMs;
    int maxCompletedJobs = kDefaultMaxCompletedJobs;
    int64_t jobTtlMs = kDefaultJobTtlMs;
};

class MasterServiceImpl : public dcp::v1::MasterHttpService {
public:
    MasterServiceImpl();
    ~MasterServiceImpl();

    void SetExecutor(std::unique_ptr<JobExecutor> executor);

    /// 设置插件运行时（用于运行时插件管理）
    void SetPluginRuntime(PluginRuntime* runtime) { m_pluginRuntime = runtime; }

    /**
     * @brief 设置已完成作业最大缓存数
     *
     * 超出时自动淘汰最老的已完成作业。0 表示不限制。
     *
     * @param maxJobs 最大缓存数
     */
    void SetMaxCompletedJobs(size_t maxJobs);

    bool IsLocalMode() const { return m_runMode == RunMode::kStandalone; }
    RunMode GetRunMode() const { return m_runMode; }

    /// 检查指定 Worker 是否已注册（供测试轮询用）
    bool IsWorkerRegistered(const std::string& endpoint) const;

    /// 获取当前作业总数（供测试轮询用）
    size_t GetJobCount() const;

    /// 获取已完成作业数（供测试轮询用）
    size_t GetCompletedJobCount() const;

    /**
     * @brief 初始化 Master 服务
     *
     * @param config 初始化配置（workersList、channel、超时等）
     * @return true 初始化成功，false 失败
     */
    bool Init(const MasterInitConfig& config);

    // ========== 作业管理（同时支持 HTTP 和 RPC）==========

    /// HTTP/RPC 提交异步作业，返回 jobId
    void SubmitJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::JobRequest* request,
        dcp::v1::JobResponse* response,
        google::protobuf::Closure* done) override;

    /// HTTP/RPC 同步计算，阻塞等待结果返回
    void Calculate(
        google::protobuf::RpcController* controller,
        const dcp::v1::JobRequest* request,
        dcp::v1::JobResponse* response,
        google::protobuf::Closure* done) override;

    /// HTTP/RPC 查询作业状态和结果
    void QueryJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::QueryJobRequest* request,
        dcp::v1::QueryJobResponse* response,
        google::protobuf::Closure* done) override;

    // ========== Worker 管理（南向 RPC）==========

    /// RPC Worker 注册（Worker → Master）
    void RegisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::RegisterWorkerRequest* request,
        dcp::v1::RegisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    /// RPC Worker 注销（Worker → Master）
    void UnregisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::UnregisterWorkerRequest* request,
        dcp::v1::UnregisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    /// RPC 列出所有已注册的算法
    void ListAlgorithms(
        google::protobuf::RpcController* controller,
        const dcp::v1::ListAlgorithmsRequest* request,
        dcp::v1::ListAlgorithmsResponse* response,
        google::protobuf::Closure* done) override;

    // ========== 插件管理（运行时动态加载/卸载）==========

    /// RPC 动态加载插件
    void LoadPlugin(
        google::protobuf::RpcController* controller,
        const dcp::v1::LoadPluginRequest* request,
        dcp::v1::LoadPluginResponse* response,
        google::protobuf::Closure* done) override;

    /// RPC 动态卸载插件
    void UnloadPlugin(
        google::protobuf::RpcController* controller,
        const dcp::v1::UnloadPluginRequest* request,
        dcp::v1::UnloadPluginResponse* response,
        google::protobuf::Closure* done) override;

    /// RPC 列出已加载插件
    void ListPlugins(
        google::protobuf::RpcController* controller,
        const dcp::v1::ListPluginsRequest* request,
        dcp::v1::ListPluginsResponse* response,
        google::protobuf::Closure* done) override;

    // ========== Worker 注册/注销（供 RPC 处理器调用） ==========

    /// 非 RPC 版 Worker 注册（WorkerSchedulerClient 直接调用）
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response);

    /// 非 RPC 版 Worker 注销
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response);

    /// 非 RPC 版提交作业（供 Worker 回调或 Standalone 内部调用）
    void SubmitJob(const std::string& algorithm,
                   const std::string& inputPayload,
                   dcp::v1::JobResponse* response);

    /**
     * @brief 查询作业状态（非 RPC 版本，直接委托 JobRuntime）
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response) {
        m_jobRuntime->QueryJob(jobId, response);
    }

private:
    /**
     * @brief 验证作业请求参数
     *
     * @param algorithm 算法名称
     * @param inputPayload 输入数据
     * @return ErrorCode::kOk(0) 表示通过，其他表示错误码
     */
    ErrorCode ValidateJobRequest(const std::string& algorithm,
                                  const std::string& inputPayload);

    /**
     * @brief 验证并分发作业
     *
     * @param algorithm 算法名称
     * @param inputPayload 输入数据
     * @param[out] jobId 成功时返回作业 ID
     * @return ErrorCode::kOk(0) 表示成功，其他表示错误码
     */
    ErrorCode DispatchJob(const std::string& algorithm,
                          const std::string& inputPayload,
                          std::string* jobId);

    /**
     * @brief 确保 Worker 列表文件所在目录和文件存在
     *
     * @param workerListPath 文件路径
     * @return true 成功，false 失败
     */
    bool EnsureWorkerListFile(const std::string& workerListPath);

    /**
     * @brief 启动时全量健康检查，清理 workers.list 中已死亡的 Worker 残留
     *
     * 遍历 m_workerRegistry 中所有 endpoint，逐一 HTTP GET /health 探测，
     * 不可达的立即 Unregister。仅在 DISTRIBUTED 模式下调用。
     */
    void VerifyAndCleanDeadWorkers();

    /**
     * @brief 对单个 Worker endpoint 做 /health 探测
     *
     * @return true 可达，false 不可达
     */
    static bool ProbeHealth(const std::string& endpoint);

    // ==================== Worker 残留清理 — 场景覆盖分析 ====================
    //
    // 当前已覆盖的场景：
    //   正常退出 (SIGTERM/SIGINT)   → WorkerApp::Stop() 显式调 Unregister       ✅
    //   异常退出 (栈展开/未捕获异常)  → ~WorkerApp() 析构兜底 Stop() → Unregister ✅
    //   Master 冷启动               → VerifyAndCleanDeadWorkers() 全量 /health   ✅
    //
    // Worker 侧不可能覆盖的场景（信号机制限制）：
    //   SIGKILL (kill -9)   → 内核直接终止进程，用户态代码 100% 无法执行  ❌
    //   OOM Killer          → 内核发 SIGKILL，同上                        ❌
    //   网络分区             → Worker 进程存活，但 Master 不可达             ❌
    //   宿主机断电/崩溃       → 无人能调 Unregister                          ❌
    //
    // 以上场景只能从 Master 侧解决：
    //
    // TODO(方案二): 定期健康检查驱逐（HealthCheckRoutine）
    //   Master 侧主动探测，不依赖 Worker 配合，覆盖 SIGKILL / OOM / 网络分区。
    //   实现：
    //     a. WorkerRegistry 增加失败计数器（consecutiveHealthFailures）
    //     b. MasterServiceImpl 启动后台 bthread，每 30s 遍历 endpoint 探测 /health
    //     c. 连续失败 N 次（默认 3）后自动 Unregister
    //   配置项：healthCheckIntervalMs(30000) / healthCheckMaxFailures(3)
    //
    // TODO(方案三): TTL 租约驱逐
    //   Worker 主动续租，Master 被动清理过期者，精度高于被动健康检查。
    //   Worker 端：
    //     a. WorkerSchedulerClient 启动后台 bthread，每 leaseTtlMs/3 间隔调 RenewLease RPC
    //     b. RegisterWorkerRequest 新增 lease_ttl_ms 字段（或新增独立 RenewLease RPC）
    //   Master 端：
    //     a. WorkerRegistry::m_workerAlgorithms 的 value 增加 int64_t lastRenewMs 时间戳
    //     b. RegisterWorker / RenewLease 调用时更新 lastRenewMs
    //     c. MasterServiceImpl 后台 bthread 每 leaseTtlMs/2 调用 EvictExpiredWorkers(ttlMs)
    //     d. 驱逐条件：currentTimeMs - lastRenewMs > leaseTtlMs
    //   协议变更：scheduler.proto 的 RegisterWorkerRequest 新增 lease_ttl_ms 字段
    //   优势：Worker 主动声明存活，漂移检测更及时，不受瞬态网络抖动误判影响
    //   风险：TTL 过长清理慢、过短误杀活跃 Worker；Master 与 Worker 需同步升级

    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<WorkerRegistry> m_workerRegistry;
    std::unique_ptr<JobDispatcher> m_jobDispatcher;
    std::unique_ptr<DispatchChannelManager> m_channelManager;
    RunMode m_runMode = RunMode::kDistributed;
    int m_calculateTimeoutMs = kDefaultCalculateTimeoutMs;

    // 插件管理
    PluginRuntime* m_pluginRuntime = nullptr;
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_IMPL_H

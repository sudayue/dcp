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
#include <mutex>
#include <string>
#include <unordered_map>

#include "Config/AppConfig.h"
#include "MasterHttp.pb.h"
#include "MasterTypes.h"
#include "Runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "DispatchChannelManager.h"
#include "JobDispatcher.h"
#include "Executor/JobExecutor.h"
#include "WorkerRegistry.h"
#include "WorkerPluginDirectory.h"

namespace dcp {

/**
 * @brief Master 服务初始化配置
 *
 * 替代原 gflags（--workers_list / --channel_* / --calculate_timeout_ms / --max_completed_jobs），
 * 由 main() 从 YAML 加载后传入。
 */
struct MasterInitConfig
{
    std::string workersList = "./Config/workers.list";
    ChannelConfig channel;
    int calculateTimeoutMs = kDefaultCalculateTimeoutMs;
    int maxCompletedJobs = kDefaultMaxCompletedJobs;
    int64_t jobTtlMs = kDefaultJobTtlMs;
    std::string controlPlaneSecret;
};

/**
 * @class MasterServiceImpl
 * @brief Master 统一服务实现 — 同时支持北向 HTTP API 和南向 RPC API
 *
 * 作业管理（HTTP + RPC）：SubmitJob / Calculate / QueryJob
 * Worker 管理（南向 RPC）：RegisterWorker / UnregisterWorker / ListAlgorithms
 * 内部通过 JobRuntime 管理作业生命周期，JobDispatcher 分发执行，
 * WorkerRegistry 维护 Worker 拓扑，DispatchChannelManager 管理 RPC 通道。
 *
 * @see dcp::v1::MasterHttpService
 * @see dcp::JobRuntime
 * @see dcp::JobDispatcher
 * @see dcp::WorkerRegistry
 */
class MasterServiceImpl : public dcp::v1::MasterHttpService
{
public:
    MasterServiceImpl();
    ~MasterServiceImpl();

    /// 设置作业执行器（本地模式注入 WorkerComponent，分布式模式注入 RpcJobExecutor）
    ///
    /// 采用 shared_ptr 共享所有权，支持执行器被多个持有方共享（如 standalone 模式下
    /// WorkerComponent 同时由 StandaloneApp 与 JobDispatcher 持有）。
    void SetExecutor(std::shared_ptr<JobExecutor> executor);

    /**
     * @brief 设置已完成作业最大缓存数
     * @param maxJobs 最大缓存数，0 表示不限制
     */
    void SetMaxCompletedJobs(size_t maxJobs);

    /// 是否本地模式（Standalone 内部使用）
    bool IsLocalMode() const { return m_runMode == RunMode::kStandalone; }
    /// 获取运行模式
    RunMode GetRunMode() const { return m_runMode; }

    /// 检查指定 Worker 是否已注册（供测试轮询用）
    bool IsWorkerRegistered(const std::string& endpoint) const;
    /// 获取当前作业总数（供测试用）
    size_t GetJobCount() const;
    /// 获取已完成作业数（供测试用）
    size_t GetCompletedJobCount() const;

    /**
     * @brief 初始化 Master 服务
     * @param config 初始化配置
     * @return true 成功
     */
    bool Init(const MasterInitConfig& config);

    // ========== 作业管理（HTTP + RPC）==========

    /// 提交异步作业，返回 jobId
    void SubmitJob(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                   dcp::v1::JobResponse* response, google::protobuf::Closure* done) override;

    /// 同步计算，阻塞等待结果
    void Calculate(google::protobuf::RpcController* controller, const dcp::v1::JobRequest* request,
                   dcp::v1::JobResponse* response, google::protobuf::Closure* done) override;

    /// 查询作业状态和结果
    void QueryJob(google::protobuf::RpcController* controller, const dcp::v1::QueryJobRequest* request,
                  dcp::v1::QueryJobResponse* response, google::protobuf::Closure* done) override;

    // ========== Worker 管理（南向 RPC）==========

    void RegisterWorker(google::protobuf::RpcController* controller, const dcp::v1::RegisterWorkerRequest* request,
                        dcp::v1::RegisterWorkerResponse* response, google::protobuf::Closure* done) override;

    void UnregisterWorker(google::protobuf::RpcController* controller, const dcp::v1::UnregisterWorkerRequest* request,
                          dcp::v1::UnregisterWorkerResponse* response, google::protobuf::Closure* done) override;

    void UpdateWorkerAlgorithms(google::protobuf::RpcController* controller,
                                const dcp::v1::UpdateWorkerAlgorithmsRequest* request,
                                dcp::v1::UpdateWorkerAlgorithmsResponse* response,
                                google::protobuf::Closure* done) override;

    void ReportWorkerSnapshot(google::protobuf::RpcController* controller,
                              const dcp::v1::ReportWorkerSnapshotRequest* request,
                              dcp::v1::ReportWorkerSnapshotResponse* response,
                              google::protobuf::Closure* done) override;

    void ListAlgorithms(google::protobuf::RpcController* controller, const dcp::v1::ListAlgorithmsRequest* request,
                        dcp::v1::ListAlgorithmsResponse* response, google::protobuf::Closure* done) override;

    /// 列出 ZIP 插件 model_info.json 元数据（独立于 ListAlgorithms）
    void ListModels(google::protobuf::RpcController* controller, const dcp::v1::ListModelsRequest* request,
                    dcp::v1::ListModelsResponse* response, google::protobuf::Closure* done) override;

    /**
     * @brief 查询作业状态（非 RPC 版本）
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    // ========== 非 RPC 重载（供测试和 Standalone 内部调用）==========

    /// 非 RPC 版 Worker 注册
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response);

    /// 非 RPC 版 Worker 注销
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request, dcp::v1::UnregisterWorkerResponse* response);

    /// 非 RPC 版 Worker 算法上报
    void UpdateWorkerAlgorithms(const dcp::v1::UpdateWorkerAlgorithmsRequest& request,
                                dcp::v1::UpdateWorkerAlgorithmsResponse* response);

    /// 非 RPC 版 Worker 插件快照上报
    void ReportWorkerSnapshot(const dcp::v1::ReportWorkerSnapshotRequest& request,
                              dcp::v1::ReportWorkerSnapshotResponse* response);

    /// 非 RPC 版提交作业（测试用，通过 id/plugin_id 路由）
    void SubmitJob(int id, const std::string& pluginId, const std::string& inputPayload,
                   dcp::v1::JobResponse* response);

private:
    bool AcceptControlPlaneNonce(std::int64_t timestampMs, const std::string& nonce, bool signatureValid);
    struct PluginRouteResolution
    {
        ErrorCode code = ErrorCode::kOk;
        std::string pluginId;
    };

    /**
     * @brief 验证作业请求参数
     * @return ErrorCode::kOk 通过，其他为错误码
     */
    ErrorCode ValidateJobRequest(int id, const std::string& pluginId, const std::string& inputPayload);

    /**
     * @brief 解析路由标识：plugin_id 优先，id → plugin_id 回退
     * @param id catalog models[].id
     * @param pluginId 客户端直接提供的 plugin_id
     * @return 解析结果；未知别名和冲突分别返回对应错误码
     */
    PluginRouteResolution ResolvePluginId(int id, const std::string& pluginId) const;

    std::string m_controlPlaneSecret;
    std::mutex m_controlPlaneAuthMutex;
    std::unordered_map<std::string, std::int64_t> m_controlPlaneNonces;

    /**
     * @brief 验证并分发作业
     * @param[out] jobId 成功时返回作业 ID
     * @return ErrorCode::kOk 成功
     */
    ErrorCode DispatchJob(int id, const std::string& pluginId, const std::string& inputPayload, std::string* jobId);

    /// 确保 workers.list 文件目录和文件存在
    bool EnsureWorkerListFile(const std::string& workerListPath);

    /// 启动时健康检查清理死亡 Worker 残留（仅分布式模式）
    void VerifyAndCleanDeadWorkers();

    /// 对单个 Worker endpoint 做 /health 探测
    static bool ProbeHealth(const std::string& endpoint);

    std::unique_ptr<JobRuntime> m_jobRuntime;                        ///< 作业运行时管理
    std::unique_ptr<WorkerRegistry> m_workerRegistry;                ///< Worker 拓扑注册表
    std::unique_ptr<WorkerPluginDirectory> m_workerPluginDirectory;  ///< Worker 实时插件快照目录
    std::unique_ptr<JobDispatcher> m_jobDispatcher;                  ///< 作业分发器
    std::unique_ptr<DispatchChannelManager> m_channelManager;        ///< RPC 通道管理
    RunMode m_runMode = RunMode::kDistributed;                       ///< 运行模式
    int m_calculateTimeoutMs = kDefaultCalculateTimeoutMs;           ///< 同步计算超时
    std::string m_masterEpoch;                                       ///< Master 进程实例标识
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_IMPL_H

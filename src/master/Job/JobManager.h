/**
 * @file JobManager.h
 * @brief Master 作业管理模块
 * @see dcp::JobDispatcher
 */

#ifndef DCP_MASTER_JOB_JOB_MANAGER_H
#define DCP_MASTER_JOB_JOB_MANAGER_H

#include <memory>
#include <string>

#include "Config/AppConfig.h"
#include "MasterHttp.pb.h"
#include "Job/MasterTypes.h"
#include "Job/JobRuntime.h"
#include "scheduler.pb.h"
#include "Job/JobDispatcher.h"
#include "Executor/JobExecutor.h"
#include "Scheduler/WorkerChannelPool.h"
#include "Scheduler/WorkerDirectory.h"

namespace dcp {

/**
 * @brief Master 服务初始化配置
 *
 * 由应用层从 YAML 加载后传入，不包含端口和协议配置。
 */
struct MasterInitConfig
{
    ChannelConfig channel;
    int dispatchMaxRetries = 2;  ///< 跨 Worker 调度失败时的最大重试次数
    int calculateTimeoutMs = kDefaultCalculateTimeoutMs;
    int maxCompletedJobs = kDefaultMaxCompletedJobs;
    int64_t jobTtlMs = kDefaultJobTtlMs;
};

/**
 * @class JobManager
 * @brief 管理作业生命周期并装配远程调度能力
 *
 * 内部通过 JobRuntime 管理作业生命周期，JobDispatcher 分发执行，
 * WorkerDirectory 提供唯一调度拓扑，WorkerChannelPool 管理 RPC 通道。
 *
 * @see dcp::JobRuntime
 * @see dcp::JobDispatcher
 * @see dcp::WorkerDirectory
 */
class JobManager
{
public:
    JobManager();
    ~JobManager();

    /// 设置作业执行器（本地模式注入 WorkerComponent，分布式模式注入 RemoteJobExecutor）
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

    /** @brief 查询作业状态 */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /** @brief 提交异步作业 */
    void SubmitJob(int id, const std::string& pluginId, const std::string& inputPayload,
                   dcp::v1::JobResponse* response);

    /** @brief 同步执行作业并等待结果 */
    void Calculate(int id, const std::string& pluginId, const std::string& inputPayload,
                   dcp::v1::JobResponse* response);

    /** @brief 聚合可用算法 */
    void ListAlgorithms(dcp::v1::ListAlgorithmsResponse* response) const;

    /** @brief 聚合插件模型元数据 */
    void ListModels(dcp::v1::ListModelsResponse* response) const;

    /** @brief 获取唯一 Worker 状态目录，供控制网关更新 */
    WorkerDirectory& GetWorkerDirectory();

private:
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

    /**
     * @brief 验证并分发作业
     * @param[out] jobId 成功时返回作业 ID
     * @return ErrorCode::kOk 成功
     */
    ErrorCode DispatchJob(int id, const std::string& pluginId, const std::string& inputPayload, std::string* jobId);

    std::unique_ptr<JobRuntime> m_jobRuntime;                ///< 作业运行时管理
    std::unique_ptr<WorkerDirectory> m_workerDirectory;      ///< Worker 实时插件快照目录
    std::unique_ptr<JobDispatcher> m_jobDispatcher;          ///< 作业分发器
    std::unique_ptr<WorkerChannelPool> m_workerChannelPool;  ///< RPC 通道管理
    RunMode m_runMode = RunMode::kDistributed;               ///< 运行模式
    int m_calculateTimeoutMs = kDefaultCalculateTimeoutMs;   ///< 同步计算超时
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_MANAGER_H

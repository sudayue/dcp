/**
 * @file JobManager.h
 * @brief Master 作业管理模块
 * @see dcp::JobDispatcher
 */

#ifndef DCP_MASTER_JOB_JOB_MANAGER_H
#define DCP_MASTER_JOB_JOB_MANAGER_H

#include <cstdint>
#include <memory>
#include <string>

#include "Application/Execution/ExecutionPort.h"
#include "Application/Model/ModelIndex.h"
#include "Application/Plugin/PluginAvailabilityView.h"
#include "Job/JobDispatcher.h"
#include "Job/JobRuntime.h"
#include "MasterHttp.pb.h"
#include "scheduler.pb.h"

namespace dcp {

inline constexpr int kDefaultCalculateTimeoutMs = 120000;
inline constexpr int kDefaultMaxCompletedJobs = 100;
inline constexpr std::int64_t kDefaultJobTtlMs = 10 * 60 * 1000;

/** @brief JobManager 作业生命周期配置 */
struct JobManagerConfig
{
    int calculateTimeoutMs = kDefaultCalculateTimeoutMs;
    int maxCompletedJobs = kDefaultMaxCompletedJobs;
    int64_t jobTtlMs = kDefaultJobTtlMs;
};

/**
 * @class JobManager
 * @brief 管理作业生命周期并协调应用接口
 *
 * 内部通过 JobRuntime 管理作业生命周期，通过 JobDispatcher 调用 ExecutionPort，
 * 并从 PluginAvailabilityView 与 ModelIndex 读取查询状态。该类不感知本地或远程执行方式。
 *
 * @see dcp::JobRuntime
 * @see dcp::JobDispatcher
 * @see dcp::ExecutionPort
 * @see dcp::ModelIndex
 */
class JobManager
{
public:
    JobManager(std::shared_ptr<ExecutionPort> executionPort, std::shared_ptr<PluginAvailabilityView> pluginAvailability,
               std::shared_ptr<ModelIndex> modelIndex);
    ~JobManager();

    /**
     * @brief 设置已完成作业最大缓存数
     * @param maxJobs 最大缓存数，0 表示不限制
     */
    void SetMaxCompletedJobs(size_t maxJobs);

    /// 获取当前作业总数（供测试用）
    size_t GetJobCount() const;
    /// 获取已完成作业数（供测试用）
    size_t GetCompletedJobCount() const;

    /**
     * @brief 初始化 Master 服务
     * @param config 初始化配置
     * @return true 成功
     */
    bool Init(const JobManagerConfig& config);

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
     * @param id ModelManager 上报的 Model ID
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

    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<JobDispatcher> m_jobDispatcher;
    std::shared_ptr<PluginAvailabilityView> m_pluginAvailability;
    std::shared_ptr<ModelIndex> m_modelIndex;
    int m_calculateTimeoutMs = kDefaultCalculateTimeoutMs;
};

}  // namespace dcp

#endif  // DCP_MASTER_JOB_JOB_MANAGER_H

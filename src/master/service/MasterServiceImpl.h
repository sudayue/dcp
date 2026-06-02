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
    std::string workersList = "./config/workers.list";
    ChannelConfig channel;          // connectTimeoutMs=3000, timeoutMs=120000, maxRetry=3
    int calculateTimeoutMs = 120000;
    int maxCompletedJobs = 100;
};

class MasterServiceImpl : public dcp::v1::MasterHttpService {
public:
    MasterServiceImpl();
    ~MasterServiceImpl();

    void SetExecutor(std::unique_ptr<JobExecutor> executor);

    /// 设置插件运行时（用于运行时插件管理）
    void SetPluginRuntime(PluginRuntime* runtime) { m_pluginRuntime = runtime; }

    /// 设置插件管理相关路径
    void SetPluginPaths(const std::string& genericPluginSoPath,
                        const std::string& pluginDir) {
        m_genericPluginSoPath = genericPluginSoPath;
        m_pluginDir = pluginDir;
    }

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

    /**
     * @brief 初始化 Master 服务
     *
     * @param config 初始化配置（workersList、channel、超时等）
     * @return true 初始化成功，false 失败
     */
    bool Init(const MasterInitConfig& config);

    // ========== 作业管理（同时支持 HTTP 和 RPC）==========

    void SubmitJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::JobRequest* request,
        dcp::v1::JobResponse* response,
        google::protobuf::Closure* done) override;

    void Calculate(
        google::protobuf::RpcController* controller,
        const dcp::v1::JobRequest* request,
        dcp::v1::JobResponse* response,
        google::protobuf::Closure* done) override;

    void QueryJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::QueryJobRequest* request,
        dcp::v1::QueryJobResponse* response,
        google::protobuf::Closure* done) override;

    // ========== Worker 管理（南向 RPC）==========

    void RegisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::RegisterWorkerRequest* request,
        dcp::v1::RegisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    void UnregisterWorker(
        google::protobuf::RpcController* controller,
        const dcp::v1::UnregisterWorkerRequest* request,
        dcp::v1::UnregisterWorkerResponse* response,
        google::protobuf::Closure* done) override;

    void ListAlgorithms(
        google::protobuf::RpcController* controller,
        const dcp::v1::ListAlgorithmsRequest* request,
        dcp::v1::ListAlgorithmsResponse* response,
        google::protobuf::Closure* done) override;

    // ========== 插件管理（运行时动态加载/卸载）==========

    void LoadPlugin(
        google::protobuf::RpcController* controller,
        const dcp::v1::LoadPluginRequest* request,
        dcp::v1::LoadPluginResponse* response,
        google::protobuf::Closure* done) override;

    void UnloadPlugin(
        google::protobuf::RpcController* controller,
        const dcp::v1::UnloadPluginRequest* request,
        dcp::v1::UnloadPluginResponse* response,
        google::protobuf::Closure* done) override;

    void ListPlugins(
        google::protobuf::RpcController* controller,
        const dcp::v1::ListPluginsRequest* request,
        dcp::v1::ListPluginsResponse* response,
        google::protobuf::Closure* done) override;

    // ========== Worker 注册/注销（供 RPC 处理器调用） ==========

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response);

    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response);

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

    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<WorkerRegistry> m_workerRegistry;
    std::unique_ptr<JobDispatcher> m_jobDispatcher;
    std::unique_ptr<DispatchChannelManager> m_channelManager;
    RunMode m_runMode = RunMode::kDistributed;
    int m_calculateTimeoutMs = 120000;  ///< 同步计算超时（毫秒）

    // 插件管理
    PluginRuntime* m_pluginRuntime = nullptr;
    std::string m_genericPluginSoPath;
    std::string m_pluginDir;
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_IMPL_H

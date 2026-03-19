/**
 * @file service/MasterServiceImpl.h
 * @brief Master 统一服务实现头文件
 *
 * 同时支持北向 HTTP API 和南向 RPC API，整合作业管理、任务分发、Worker 注册等核心逻辑。
 * brpc 的 json2pb 自动完成 JSON 与 protobuf 的双向转换。
 *
 * @see dcp::v1::MasterHttpService
 * @see dcp::JobRuntime
 */

#ifndef DCP_MASTER_MASTER_SERVICE_IMPL_H
#define DCP_MASTER_MASTER_SERVICE_IMPL_H

#include <atomic>
#include <memory>
#include <string>
#include <unordered_map>

#include <brpc/channel.h>

#include "MasterHttp.pb.h"
#include "registry/AlgorithmRegistry.h"
#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/WorkerSchedulerApi.h"
#include "cleanup/ResultCleanup.h"

namespace dcp {

/**
 * @struct DispatchChannelOptions
 * @brief 任务分发 Channel 的配置选项
 */
struct DispatchChannelOptions {
    int connectTimeoutMs = 3000;
    int timeoutMs = 120000;
    int maxRetry = 3;
};

/**
 * @class MasterServiceImpl
 * @brief Master 统一服务实现
 *
 * 同时处理北向 HTTP 请求和南向 RPC 请求，整合核心业务逻辑。
 */
class MasterServiceImpl : public dcp::v1::MasterHttpService, public WorkerSchedulerApi {
public:
    /** @brief 构造函数，使用 gflags 默认配置 */
    explicit MasterServiceImpl();
    /** @brief 构造函数，使用指定 Channel 配置 */
    explicit MasterServiceImpl(const DispatchChannelOptions& channelOpts);

    ~MasterServiceImpl();

    /**
     * @brief 初始化 JobRuntime 和 dispatch Channel
     *
     * 必须成功调用后服务才能处理请求。由 MasterApp::Start() 调用。
     *
     * @return true 成功，false 失败（如 workers.list 无法创建、Channel 初始化失败）
     */
    bool Init();
    /**
     * @brief 使用指定 worker 列表路径初始化（供测试使用）
     * @param workerListPath workers.list 文件路径
     * @return true 成功，false 失败
     */
    bool Init(const std::string& workerListPath);

    // ========== 作业管理（同时支持 HTTP 和 RPC）==========

    void SubmitJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::SubmitJobRequest* request,
        dcp::v1::SubmitJobResponse* response,
        google::protobuf::Closure* done) override;

    void Calculate(
        google::protobuf::RpcController* controller,
        const dcp::v1::CalculateRequest* request,
        dcp::v1::CalculateResponse* response,
        google::protobuf::Closure* done) override;

    void QueryJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::QueryJobRequest* request,
        dcp::v1::QueryJobResponse* response,
        google::protobuf::Closure* done) override;

    void CancelJob(
        google::protobuf::RpcController* controller,
        const dcp::v1::CancelJobRequest* request,
        dcp::v1::CancelJobResponse* response,
        google::protobuf::Closure* done) override;

    void CleanupResults(
        google::protobuf::RpcController* controller,
        const dcp::v1::CleanupRequest* request,
        dcp::v1::CleanupResponse* response,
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

    // ========== WorkerSchedulerApi 接口 ==========

    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;

    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

    /**
     * @brief 获取 JobRuntime 指针
     */
    JobRuntime* GetJobRuntime() { return m_jobRuntime.get(); }

    /**
     * @brief 设置算法元数据注册表（由 MasterApp 注入，RegisterWorker 时填充）
     * @param registry 注册表指针，生命周期由 MasterApp 管理
     */
    void SetAlgorithmRegistry(AlgorithmRegistry* registry) { m_algorithmRegistry = registry; }

    /**
     * @brief 提交作业（供测试和直接调用）
     * @param algorithm 算法名称，必填
     * @param inputPayload 作业输入 JSON
     * @param response 响应对象
     */
    void SubmitJob(const std::string& algorithm,
                   const std::string& inputPayload,
                   dcp::v1::SubmitJobResponse* response);

private:
    /** 单分片快速路径的调用结果 */
    struct SingleShardResult {
        int         code      = 0;
        std::string message;
        std::string status;
        std::string resultRef;
        std::string jobId;
    };

    /** Context for TaskRoutine bthread. Only used inside TaskRoutine; destructor
     *  waits for all bthreads (with timeout), so channel and self are valid for
     *  the lifetime of the bthread. Do not use ctx from other threads or after
     *  MasterServiceImpl destruction. */
    struct TaskDispatchCtx {
        std::string taskId;
        std::string jobId;
        std::string payloadJson;
        std::string algorithm;
        std::string shardKey;
        brpc::Channel* channel;
        MasterServiceImpl* self;
    };

    bool InitChannel(const std::string& workerFile, const std::string& loadBalancer,
                     const DispatchChannelOptions& opts);
    static void* TaskRoutine(void* arg);
    bool ValidateInputPayload(const std::string& payload, std::string* errorMsg) const;

    /**
     * @brief 解析输入 JSON 并生成分片列表（SubmitJob/Calculate 共用）
     *
     * @param inputPayload  原始输入 JSON 字符串
     * @param shardPayloads [out] 各分片的 payload 字符串列表
     * @param shardKeys     [out] 各分片的唯一键列表
     * @param errorMsg      [out] 失败时的错误信息
     * @return true 解析成功（即使无分片也返回单元素列表），false 解析失败
     */
    bool ParseAndShard(const std::string& inputPayload,
                       std::vector<std::string>& shardPayloads,
                       std::vector<std::string>& shardKeys,
                       std::string& errorMsg);

    /**
     * @brief Single-shard fast path: sync call Worker, no Job creation
     * @param[out] result 调用结果，含 code/message/status/resultRef/jobId
     */
    void SingleShardFastPath(const std::string& algorithm,
                             const std::string& payload,
                             SingleShardResult& result);

    bool EnsureAlgorithmChannel(const std::string& algorithm);
    brpc::Channel* GetChannelForAlgorithm(const std::string& algorithm);

    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<brpc::Channel> m_defaultChannel;
    std::unordered_map<std::string, std::unique_ptr<brpc::Channel>> m_algorithmChannels;
    DispatchChannelOptions m_channelOpts;
    std::atomic<int> m_runningBthreads{0};
    ResultCleanup m_resultCleanup;
    AlgorithmRegistry* m_algorithmRegistry = nullptr;  ///< 算法元数据注册表（非拥有）
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_IMPL_H

/**
 * @file service/MasterServiceImpl.h
 * @brief Master 统一服务实现头文件
 *
 * 同时支持北向 HTTP API 和南向 RPC API，整合作业管理、作业分发、Worker 注册等核心逻辑。
 * brpc 的 json2pb 自动完成 JSON 与 protobuf 的双向转换。
 *
 * 两种运行模式（单机/分布式）均通过 JobExecutor 抽象统一执行路径：
 * - 单机模式：SetExecutor 注入 LocalJobExecutor
 * - 分布式模式：Init 时自动创建 RpcJobExecutor
 *
 * @see dcp::v1::MasterHttpService
 * @see dcp::JobRuntime
 */

#ifndef DCP_MASTER_MASTER_SERVICE_IMPL_H
#define DCP_MASTER_MASTER_SERVICE_IMPL_H

#include <atomic>
#include <memory>
#include <string>

#include "MasterHttp.pb.h"
#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/WorkerSchedulerApi.h"
#include "service/DispatchChannelManager.h"
#include "cleanup/ResultCleanup.h"
#include "executor/JobExecutor.h"

namespace dcp {

/**
 * @brief RESTful 路由映射表
 *
 * 定义 HTTP 路径到 MasterHttpService 方法的映射关系。
 * StandaloneApp 和 MasterApp 共用此映射，确保两种模式 API 一致。
 */
extern const char* kRestfulMapping;

/**
 * @enum RunMode
 * @brief 服务运行模式
 *
 * 显式区分单机模式和分布式模式，便于日志输出和调试。
 */
enum class RunMode {
    kStandalone,   ///< 单机模式：算法在进程内执行
    kDistributed   ///< 分布式模式：通过 RPC 分发到 Worker 执行
};

/**
 * @class MasterServiceImpl
 * @brief Master 统一服务实现
 *
 * 同时处理北向 HTTP 请求和南向 RPC 请求，整合核心业务逻辑。
 * 两种运行模式通过 JobExecutor 抽象统一，不再有 if/else 分支。
 */
class MasterServiceImpl : public dcp::v1::MasterHttpService, public WorkerSchedulerApi {
public:
    /** @brief 构造函数，使用 gflags 默认配置 */
    explicit MasterServiceImpl();
    /** @brief 构造函数，使用指定 Channel 配置 */
    explicit MasterServiceImpl(const DispatchChannelOptions& channelOpts);

    ~MasterServiceImpl();

    /**
     * @brief 设置作业执行器
     *
     * 设置后使用指定执行器替代默认行为。
     * 必须在 Init() 之前调用。
     *
     * @param executor 作业执行器，所有权转移
     */
    void SetExecutor(std::unique_ptr<JobExecutor> executor);

    /**
     * @brief 设置输出目录
     *
     * @param outputDir 输出目录路径
     */
    void SetOutputDir(const std::string& outputDir);

    /**
     * @brief 检查是否使用本地执行模式
     */
    bool IsLocalMode() const { return m_runMode == RunMode::kStandalone; }

    /**
     * @brief 获取当前运行模式
     */
    RunMode GetRunMode() const { return m_runMode; }

    /**
     * @brief 初始化 JobRuntime 和 dispatch Channel
     *
     * 必须成功调用后服务才能处理请求。由 MasterApp::Start() 调用。
     * 分布式模式下自动创建 RpcJobExecutor。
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
     * @brief 提交作业（供测试和直接调用）
     * @param algorithm 算法名称，必填
     * @param inputPayload 作业输入 JSON
     * @param response 响应对象
     */
    void SubmitJob(const std::string& algorithm,
                   const std::string& inputPayload,
                   dcp::v1::SubmitJobResponse* response);

private:
    /** Context for JobRoutine bthread. Only used inside JobRoutine; destructor
     *  waits for all bthreads (with timeout), so self is valid for the lifetime
     *  of the bthread. Do not use ctx from other threads or after
     *  MasterServiceImpl destruction. */
    struct JobDispatchCtx {
        std::string jobId;
        google::protobuf::Any payloadAny;  ///< 算法载荷（JsonPayload 或算法特定 Request）
        std::string algorithm;
        std::string outputDir;     ///< 输出目录（创建时确定，避免重复计算）
        MasterServiceImpl* self;
    };

    static void* JobRoutine(void* arg);
    void DispatchJobAsync(const std::string& jobId);

    std::unique_ptr<JobRuntime> m_jobRuntime;
    std::unique_ptr<JobExecutor> m_executor;  ///< 作业执行器（单机/分布式统一）
    std::unique_ptr<DispatchChannelManager> m_channelManager;  ///< Channel 管理
    RunMode m_runMode = RunMode::kDistributed;  ///< 运行模式（SetExecutor 时切换为 Standalone）
    std::string m_outputDir;  ///< 输出目录（可覆盖 gflags）
    std::atomic<int> m_runningBthreads{0};
    ResultCleanup m_resultCleanup;
};

/**
 * @brief 解析 oneof payload_oneof 为统一的 Any
 *
 * 根据 protobuf oneof case 判断使用 input_payload 还是 payload：
 * - kPayload: 直接透传 Any
 * - kInputPayload: 打包为 JsonPayload → Any
 * - PAYLOAD_ONEOF_NOT_SET: 报错
 *
 * @param requestAny  request 中的 payload 字段（Any）
 * @param inputPayload request 中的 input_payload 字段（string）
 * @param oneofCase   oneof case 值
 * @param[out] resolvedAny 解析后的 Any
 * @param[out] errorMsg 错误信息
 * @return true 解析成功，false 失败
 */
bool ResolvePayload(const google::protobuf::Any& requestAny,
                    const std::string& inputPayload,
                    int oneofCase,
                    google::protobuf::Any* resolvedAny,
                    std::string* errorMsg);

/**
 * @brief 将 JSON 字符串打包为 JsonPayload → Any
 *
 * @param jsonStr 原始 JSON 字符串
 * @return 打包后的 Any
 */
google::protobuf::Any PackJsonPayload(const std::string& jsonStr);

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_IMPL_H

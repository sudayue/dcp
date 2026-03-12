/**
 * @file service/MasterService.h
 * @brief Master 核心服务头文件
 *
 * 负责作业提交、查询、取消，Worker 注册/心跳等核心编排逻辑。
 * 是 Master 模块的核心业务逻辑实现。
 *
 * @section master_service_design 设计原理
 *
 * MasterService 作为 Master 的核心服务层，职责包括：
 * - 接收北向 HTTP/RPC 请求（通过 MasterServiceImpl 适配）
 * - 管理作业和任务的完整生命周期
 * - 分发任务到 Worker（通过 brpc Channel）
 * - 管理 Worker 注册和心跳
 *
 * @section master_service_dispatch 任务分发机制
 *
 * 任务分发采用 bthread 同步 RPC 模式：
 * - 每个 Task 创建一个 bthread 执行 RPC 调用
 * - brpc Channel 内置 timeout/retry/circuit_breaker/backup_request
 * - 使用 file:// 命名服务实现 Worker 负载均衡
 *
 * @see dcp::MasterServiceImpl
 * @see dcp::JobRuntime
 */

#ifndef DCP_MASTER_MASTER_SERVICE_H
#define DCP_MASTER_MASTER_SERVICE_H

#include <atomic>
#include <memory>
#include <string>

#include <brpc/channel.h>

#include "runtime/JobRuntime.h"
#include "scheduler.pb.h"
#include "service/SchedulerServiceModel.h"

namespace dcp {

/**
 * @struct DispatchChannelOptions
 * @brief 任务分发 Channel 的配置选项
 *
 * 定义与 Worker 通信的 brpc Channel 参数。
 */
struct DispatchChannelOptions {
    int connectTimeoutMs = 3000;   ///< 连接超时（毫秒），默认 3 秒
    int timeoutMs = 120000;        ///< RPC 超时（毫秒），默认 2 分钟
    int maxRetry = 3;              ///< 最大重试次数，默认 3 次
};

/**
 * @class MasterService
 * @brief Master 核心服务
 *
 * 实现 Master 的核心业务逻辑，继承 WorkerSchedulerApi 接口
 * 以支持 Worker 注册、心跳、注销操作。
 *
 * @section master_service_lifecycle 生命周期
 *
 * 1. 构造：初始化 JobRuntime 和 brpc Channel
 * 2. 运行：处理作业和 Worker 请求
 * 3. 析构：等待所有分发 bthread 完成
 */
class MasterService : public WorkerSchedulerApi {
public:
    /**
     * @brief 构造函数
     *
     * 初始化 JobRuntime 和分发 Channel。
     *
     * @param channelOpts Channel 配置，nullptr 时使用生产默认值
     */
    explicit MasterService(const DispatchChannelOptions* channelOpts = nullptr);

    /**
     * @brief 析构函数
     *
     * 等待所有进行中的任务分发 bthread 完成。
     */
    ~MasterService();

    /**
     * @brief 提交作业
     *
     * 解析输入 payload，应用分片策略，创建任务并分发到 Worker。
     *
     * @param inputPayload 输入 JSON 配置
     * @param requestId 请求追踪 ID
     * @param[out] response 响应对象
     */
    void SubmitJob(const std::string& inputPayload,
                   const std::string& requestId,
                   dcp::v1::SubmitJobResponse* response);

    /**
     * @brief 查询作业状态
     *
     * @param jobId 作业 ID
     * @param[out] response 响应对象
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /**
     * @brief 取消作业
     *
     * @param jobId 作业 ID
     * @param reason 取消原因
     * @param[out] response 响应对象
     */
    void CancelJob(const std::string& jobId,
                   const std::string& reason,
                   dcp::v1::CancelJobResponse* response);

    /**
     * @brief 注册 Worker
     *
     * 实现 WorkerSchedulerApi 接口。
     *
     * @param request 注册请求
     * @param[out] response 响应对象
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;

    /**
     * @brief 处理 Worker 心跳
     *
     * 实现 WorkerSchedulerApi 接口。
     *
     * @param request 心跳请求
     * @param[out] response 响应对象
     */
    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response) override;

    /**
     * @brief 注销 Worker
     *
     * 实现 WorkerSchedulerApi 接口。
     *
     * @param request 注销请求
     * @param[out] response 响应对象
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

    /**
     * @brief 获取 JobRuntime 指针
     *
     * 用于访问作业运行时状态。
     *
     * @return JobRuntime 指针
     */
    JobRuntime* GetJobRuntime() { return m_jobRuntime.get(); }

private:
    /**
     * @struct TaskDispatchCtx
     * @brief 任务分发上下文
     *
     * 封装任务分发所需的所有信息，传递给 bthread 执行函数。
     */
    struct TaskDispatchCtx {
        std::string taskId;      ///< 任务 ID
        std::string jobId;       ///< 作业 ID
        std::string payloadJson; ///< 任务配置 JSON
        brpc::Channel* channel;  ///< brpc Channel（不拥有）
        MasterService* self;     ///< MasterService 实例指针
    };

    /**
     * @brief 初始化分发 Channel
     *
     * 创建并配置 brpc Channel，连接到 Worker 集群。
     *
     * @param workerFile Worker 列表文件路径
     * @param loadBalancer 负载均衡策略（如 "rr"）
     * @param connectTimeoutMs 连接超时（毫秒）
     * @param timeoutMs RPC 超时（毫秒）
     * @param maxRetry 最大重试次数
     * @return true 成功，false 失败
     */
    bool InitChannel(const std::string& workerFile, const std::string& loadBalancer,
                     int connectTimeoutMs, int timeoutMs, int maxRetry);

    /**
     * @brief 任务分发 bthread 入口函数
     *
     * 同步调用 Worker 的 ExecuteTask RPC，更新任务状态。
     *
     * @param arg TaskDispatchCtx 指针
     * @return nullptr
     */
    static void* TaskRoutine(void* arg);

    /**
     * @brief 验证输入 payload
     *
     * 检查 payload 格式是否有效。
     *
     * @param payload 输入 JSON 字符串
     * @param[out] errorMsg 错误消息
     * @return true 有效，false 无效
     */
    bool ValidateInputPayload(const std::string& payload, std::string* errorMsg) const;

    std::unique_ptr<JobRuntime> m_jobRuntime;    ///< 作业运行时（拥有）
    std::unique_ptr<brpc::Channel> m_channel;    ///< 分发 Channel（拥有）
    std::atomic<int> m_runningBthreads{0};       ///< 运行中的分发 bthread 数量
};

}  // namespace dcp

#endif  // DCP_MASTER_MASTER_SERVICE_H

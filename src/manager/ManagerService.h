/**
 * @file ManagerService.h
 * @brief Manager 核心服务头文件
 *
 * 本文件定义了 Manager 核心业务编排服务，统一北向和南向 API 为 protobuf 类型。
 * 不处理 HTTP 细节，不直接处理 JSON。
 *
 * @see dcp::WorkerSchedulerApi
 * @see dcp::ManagerStore
 * @see dcp::TaskDispatcher
 */

#ifndef DCP_MANAGER_MANAGER_SERVICE_H
#define DCP_MANAGER_MANAGER_SERVICE_H

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

#include "bthread/bthread.h"
#include "bthread/unstable.h"
#include "core/LeaseManager.h"
#include "core/TaskDispatcher.h"
#include "core/WorkerRegistry.h"
#include "scheduler.pb.h"
#include "service/SchedulerServiceModel.h"
#include "store/ManagerStore.h"
#include "store/WorkerStore.h"

namespace dcp {

/**
 * @class ManagerService
 * @brief Manager 核心服务
 *
 * 负责作业提交、查询、取消，Worker 注册/心跳，任务结果上报等核心编排逻辑。
 * 北向和南向 API 均使用 protobuf 类型，无双重数据模型。
 */
class ManagerService : public WorkerSchedulerApi {
public:
    /**
     * @brief Manager 服务配置选项
     */
    struct Options {
        std::string storeType;           ///< 存储类型（如 "memory"）
        std::string dbPath;              ///< 数据库路径（持久化存储时使用）
        uint32_t heartbeatIntervalSec = 5;    ///< 心跳间隔（秒）
        uint64_t heartbeatTimeoutMs = 15000;  ///< 心跳超时（毫秒）
        uint64_t leaseTimeoutMs = 60000;      ///< 任务租约超时（毫秒）
        uint32_t maxRetryAttempts = 5;        ///< 最大重试次数
        std::vector<uint64_t> retryIntervalsMs; ///< 重试间隔序列（毫秒）
        std::string workerRegistryFile;  ///< Worker 列表文件路径（workers.list）
        std::string loadBalancer;        ///< 负载均衡策略（如 "rr"）

        Options() : storeType("memory"), dbPath(""),
                    workerRegistryFile("./config/workers.list"),
                    loadBalancer("rr") {}
    };

    /**
     * @brief 构造函数
     * @param options 服务配置选项
     * @param nowMsProvider 当前时间毫秒回调（用于测试注入）
     */
    explicit ManagerService(
        const Options& options,
        const std::function<uint64_t()>& nowMsProvider);

    /**
     * @brief 默认构造函数
     * 使用默认配置和系统时钟
     */
    explicit ManagerService();

    /**
     * @brief 析构函数
     */
    ~ManagerService();

    // ==================== 北向 API（protobuf 类型）====================

    /**
     * @brief 提交作业
     * @param inputPayload 输入负载 JSON 字符串
     * @param requestId 请求链路 ID
     * @param response 输出响应（由调用方分配）
     */
    void SubmitJob(const std::string& inputPayload, const std::string& requestId,
                   dcp::v1::SubmitJobResponse* response);

    /**
     * @brief 查询作业状态
     * @param jobId 作业 ID
     * @param response 输出响应（由调用方分配）
     */
    void QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response);

    /**
     * @brief 取消作业
     * @param jobId 作业 ID
     * @param reason 取消原因
     * @param response 输出响应（由调用方分配）
     */
    void CancelJob(const std::string& jobId, const std::string& reason,
                   dcp::v1::CancelJobResponse* response);

    // ==================== 南向 API（WorkerSchedulerApi 接口）====================

    /**
     * @brief 注册 Worker
     * @param request 注册请求
     * @param response 注册响应
     */
    void RegisterWorker(const dcp::v1::RegisterWorkerRequest& request,
                        dcp::v1::RegisterWorkerResponse* response) override;

    /**
     * @brief 接收 Worker 心跳
     * @param request 心跳请求
     * @param response 心跳响应
     */
    void Heartbeat(const dcp::v1::HeartbeatRequest& request,
                   dcp::v1::HeartbeatResponse* response) override;

    /**
     * @brief 注销 Worker
     * @param request 注销请求
     * @param response 注销响应
     */
    void UnregisterWorker(const dcp::v1::UnregisterWorkerRequest& request,
                          dcp::v1::UnregisterWorkerResponse* response) override;

    /**
     * @brief 上报任务执行结果
     * @param request 结果上报请求
     * @param response 结果上报响应
     */
    void ReportTaskResult(const dcp::v1::ReportResultRequest& request,
                          dcp::v1::ReportResultResponse* response) override;

    /**
     * @brief 获取存储接口
     * @return ManagerStore 指针（不转移所有权）
     */
    ManagerStore* GetStore() { return m_store.get(); }

    /**
     * @brief 获取 Worker 存储接口
     * @return WorkerStore 指针（不转移所有权）
     */
    WorkerStore* GetWorkerStore() { return m_workerStore.get(); }

    /**
     * @brief 获取 Worker 注册表
     * @return WorkerRegistry 指针（不转移所有权）
     */
    WorkerRegistry* GetWorkerRegistry() { return m_workerRegistry.get(); }

private:
    /**
     * @brief 校验输入负载
     * @param payload 负载字符串
     * @param errorMsg 错误信息输出
     * @return 是否有效
     */
    bool ValidateInputPayload(const std::string& payload, std::string* errorMsg) const;

    /**
     * @brief 默认时钟：返回当前毫秒时间戳
     */
    static uint64_t DefaultNowMs();

    /**
     * @brief 初始化存储
     */
    void InitializeStore(const Options& options, const std::function<uint64_t()>& nowMsProvider);

    /**
     * @brief 清理定时器回调包装
     * @param arg ManagerService 指针
     */
    static void OnCleanupTimerWrapper(void* arg);

    /**
     * @brief 调度下一次离线 Worker 清理
     */
    void ScheduleNextCleanup();

    /**
     * @brief 清理超时离线 Worker
     */
    void CleanupOfflineWorkers();

    uint32_t m_heartbeatIntervalSec;   ///< 心跳间隔（秒）
    uint64_t m_heartbeatTimeoutMs;     ///< 心跳超时（毫秒）
    uint64_t m_leaseTimeoutMs;         ///< 任务租约超时（毫秒）
    std::unique_ptr<ManagerStore> m_store;        ///< 作业/任务存储
    std::unique_ptr<WorkerStore> m_workerStore;   ///< Worker 状态存储
    std::unique_ptr<LeaseManager> m_leaseManager; ///< 租约管理器
    std::unique_ptr<WorkerRegistry> m_workerRegistry; ///< Worker 注册表
    std::unique_ptr<TaskDispatcher> m_taskDispatcher; ///< 任务分发器

    std::atomic<bool> m_running;       ///< 运行标志
    bthread_timer_t m_cleanupTimerId;  ///< 清理定时器 ID
    static constexpr uint64_t kWorkerCleanupIntervalMs = 5000; ///< 清理间隔（毫秒）
};

}  // namespace dcp

#endif  // DCP_MANAGER_MANAGER_SERVICE_H

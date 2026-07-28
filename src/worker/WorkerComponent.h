/**
 * @file WorkerComponent.h
 * @brief Worker 组件 — 整合插件路由 + 插件注册 + 执行调度
 *
 * Worker 角色核心组件，组合：
 *   - PluginRegistry（route_key → 插件实例路由）
 *   - PluginRegService（接收插件注册 RPC）
 *   - brpc Channel 缓存
 *   - 同步计算与异步任务执行入口
 */

#ifndef DCP_WORKER_WORKER_COMPONENT_H
#define DCP_WORKER_WORKER_COMPONENT_H

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "PluginManager/PluginMetadataStore.h"
#include "PluginManager/PluginRegService.h"
#include "PluginManager/PluginRuntimeDirectory.h"
#include "Task/ExecutionCapacity.h"
#include "Task/TaskCoordinator.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"
#include "worker_control.pb.h"

namespace dcp {

struct WorkerComponentOptions
{
    std::size_t maxTasks = 4;                                                  ///< 共享执行容量
    std::int64_t pluginLeaseTtlMs = kDefaultPluginLeaseTtlMs;                  ///< Plugin 租约 TTL（ms）
    std::int64_t healthProbeIntervalMs = kDefaultWorkerHealthProbeIntervalMs;  ///< 健康探测间隔（ms）
    int healthProbeRpcTimeoutMs = 1000;                                        ///< 单次健康探测 deadline（ms）
    std::size_t maxConcurrentHealthProbes = 4;                                 ///< 健康探测并发窗口
    PluginChannelPoolOptions pluginChannel;                                    ///< Plugin RPC Channel 策略
    PluginHandshakeOptions pluginHandshake;                                    ///< 注册反向握手策略
    TaskCoordinatorOptions taskCoordinator;                                    ///< 异步任务协调策略
};

struct WorkerPluginProjection
{
    std::uint64_t sourceGeneration = 0;              ///< Plugin 目录来源代次
    std::vector<dcp::v1::PluginDescriptor> plugins;  ///< 当前有效 Plugin 描述
    std::vector<std::string> supportedRouteKeys;     ///< 当前支持的 route_key 集合
};

/**
 * @class WorkerComponent
 * @brief Worker 侧插件自注册与执行组件
 *
 * 负责插件自注册管理和执行路由：
 *   1. 启动 PluginRegService 接收插件注册
 *   2. 维护 PluginRegistry（route_key → instance route）
 *   3. 管理 brpc Channel 池（endpoint + instance_id → Channel + Stub）
 *   4. 提供 CalculateTask、StartTask 和 GetTask 入口给 WorkerExecutionServiceImpl 调用
 *
 */
class WorkerComponent
{
public:
    /// @param maxTasks 最大并发作业数
    /// @param pluginLeaseTtlMs 授予插件的租约 TTL（ms），默认 30s；测试可调小以加速失效驱逐
    /// @param healthProbeIntervalMs 健康探测周期（ms），默认 30s
    explicit WorkerComponent(std::size_t maxTasks = 4, std::int64_t pluginLeaseTtlMs = kDefaultPluginLeaseTtlMs,
                             std::int64_t healthProbeIntervalMs = kDefaultWorkerHealthProbeIntervalMs);
    /** @brief 使用完整运行策略构造 Worker 执行内核 */
    explicit WorkerComponent(WorkerComponentOptions options);
    /** @brief 停止后台探测并销毁执行内核 */
    ~WorkerComponent();

    /** @brief 禁止复制执行内核 */
    WorkerComponent(const WorkerComponent&) = delete;
    /** @brief 禁止复制赋值执行内核 */
    WorkerComponent& operator=(const WorkerComponent&) = delete;

    // ========== 查询 ==========

    /** @brief 检查 route_key 是否已注册 */
    bool HasPlugin(const std::string& routeKey) const;

    /** @brief 列出所有已注册的 route_key */
    std::vector<std::string> ListPlugins() const;

    /** @brief 获取已注册插件数量 */
    size_t GetPluginCount() const;

    /** @brief 根据 function 名查找对应的 route_key */
    std::optional<std::string> FindRouteKeyByFunction(const std::string& function) const;

    /** @brief 根据 plugin_id 反向查找 route_key */
    std::optional<std::string> FindRouteKeyByPluginId(std::int64_t pluginId) const;

    /** @brief 列出所有已注册的 function 名 */
    std::vector<std::string> ListAlgorithms() const;

    /** @brief 清空路由表与缓存的 Channel */
    void StopAll();

    /** @brief 启动后台健康探测 bthread（层 3：清理崩溃且永不重注册的插件残留） */
    bool StartHealthProbe();

    /** @brief 停止健康探测 bthread 并 join（析构/StopAll 前调用） */
    void StopHealthProbe();

    /** @brief 启动/停止异步 Execution 状态监控 */
    bool StartTaskMonitor();
    void StopTaskMonitor();

    /**
     * @brief 创建绑定到固定 Plugin 实例的异步任务
     * @return 供协议 Adapter 映射的类型化失败原因
     */
    WorkerExecutionFailureReason StartTask(const dcp::v1::StartTaskRequest& request,
                                           dcp::v1::StartTaskResponse* response);
    /**
     * @brief 查询 Worker 保存的异步任务状态
     * @return 供协议 Adapter 映射的类型化失败原因
     */
    WorkerExecutionFailureReason GetTask(const dcp::v1::GetTaskRequest& request, dcp::v1::GetTaskResponse* response);
    /**
     * @brief 同步执行绑定到指定 route_key 的计算
     * @return 供协议 Adapter 映射的类型化失败原因
     */
    WorkerExecutionFailureReason CalculateTask(const dcp::v1::CalculateTaskRequest& request,
                                               dcp::v1::CalculateTaskResponse* response);

    /** @brief 返回当前共享执行数 */
    std::size_t ActiveTaskCount() const;
    /** @brief 返回共享执行容量上限 */
    std::size_t MaxTaskCount() const;
    /** @brief 捕获共享执行负载与来源代次 */
    LoadSnapshot CaptureLoadSnapshot() const;
    /** @brief 设置锁外任务事件回调 */
    void SetTaskEventCallback(TaskCoordinator::EventCallback callback);
    /** @brief 设置锁外负载变化回调 */
    void SetTaskLoadChangedCallback(std::function<void()> callback);

    // ========== 插件管理服务访问 ==========

    /** @brief 获取 PluginRegService（注册到 brpc Server） */
    PluginRegService* GetRegService();

    /** @brief 初始化 SQLite 插件元数据存储 */
    bool InitDatabase(const std::string& databasePath = "data/plugins.db");

    /** @brief 持久化插件信息到 SQLite（RegisterPlugin 成功后调用） */
    void SavePlugin(const std::string& routeKey, int port, const std::string& version, std::int64_t pluginId,
                    const std::string& modelInfoJson, const std::vector<std::string>& algorithms,
                    const std::string& type = "");

    /** @brief 从 SQLite 删除插件信息（Unregister/Evict 时调用） */
    void DeletePlugin(const std::string& routeKey);

    /** @brief 获取所有当前活动插件信息，并使用持久化元数据补充描述 */
    std::vector<dcp::v1::PluginDescriptor> GetPluginsInfo() const;

    /** @brief 从当前有效租约目录生成 Master 全量快照 */
    std::vector<dcp::v1::PluginDescriptor> ListLivePluginInfos() const;

    /** @brief 聚合当前有效实例的能力路由 */
    std::vector<std::string> ListSupportedRouteKeys() const;
    /** @brief 从 Plugin 目录来源锁内的一次捕获构造不可变能力投影 */
    WorkerPluginProjection CapturePluginProjection() const;

private:
    struct HealthProbeContext
    {
        WorkerComponent* component = nullptr;
        PluginRoute route;
    };

    /**
     * @brief 驱逐失效插件（层 2 / 层 3 共用）
     *
     * 从 PluginRegistry、Channel 池中清除该 route_key，
     * 并经 PluginRegService 的算法变更回调通知 WorkerApp 上报 Master。
     * @return true 发生了清除（路由原先存在）
     */
    bool EvictPlugin(const PluginRoute& route, const char* reason);

    /** @brief 记录反向 RPC 失败，达到连续失败阈值时清理实例 */
    bool RecordPluginHealthFailure(const PluginRoute& route, const char* reason);

    /** @brief 统一处理目录发布的插件实例移除事件 */
    void HandlePluginRemoved(const PluginRemovedEvent& event);

    /** @brief 健康探测 bthread 入口 */
    static void* HealthProbeRoutine(void* arg);
    /** @brief 单个 Plugin 健康探测 bthread 入口 */
    static void* ProbePluginRoutine(void* arg);
    /** @brief 以固定窗口执行一轮健康探测 */
    void ProbePluginsOnce(bool stopAware);
    /** @brief 对一个精确 Plugin 实例执行带 deadline 的健康探测 */
    void ProbePlugin(const PluginRoute& route);

    /** @brief 为 route_key 选择并固定一个有效 Plugin 实例 */
    std::optional<PluginExecutionTarget> SelectExecutionTarget(const std::string& routeKey);
    /** @brief 向固定实例分发异步执行启动请求 */
    ExecutionStartDispatchResult DispatchStartExecution(const PluginExecutionTarget& target, const std::string& jobId,
                                                        const std::string& payloadJson);
    /** @brief 向固定实例查询异步 Execution 状态 */
    ExecutionQueryResult DispatchGetExecution(const PluginExecutionTarget& target, const std::string& jobId);
    /** @brief 成功访问当前插件实例后清零连续健康失败计数 */
    void RecordPluginRpcSuccess(const PluginExecutionTarget& target);
    /** @brief 将任务绑定目标转换为精确目录路由身份 */
    static PluginRoute ToPluginRoute(const PluginExecutionTarget& target);

    std::unique_ptr<PluginRuntimeDirectory> m_pluginDirectory;
    std::unique_ptr<PluginRegService> m_regService;
    ExecutionCapacity m_executionCapacity;
    std::unique_ptr<TaskCoordinator> m_taskCoordinator;

    std::unique_ptr<PluginMetadataStore> m_metadataStore;

    // 健康探测（层 3）
    std::atomic<bool> m_healthProbeRunning{false};
    bool m_healthProbeStarted{false};
    bthread_t m_healthProbeBthread{};
    bthread::Mutex m_healthProbeWaitMutex;           ///< 保护停止通知与周期等待，避免丢失唤醒
    bthread::ConditionVariable m_healthProbeWaitCv;  ///< 停机时唤醒健康探测 bthread
    std::int64_t m_pluginLeaseTtlMs;                 ///< 授予插件的租约 TTL（ms），由 Worker 配置注入
    std::int64_t m_healthProbeIntervalMs;            ///< 健康探测周期（ms），由 Worker 配置注入
    int m_healthProbeRpcTimeoutMs;                   ///< 单次健康探测 RPC deadline（ms）
    std::size_t m_maxConcurrentHealthProbes;         ///< 同时执行的健康探测上限
};

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_COMPONENT_H

/**
 * @file WorkerComponent.h
 * @brief Worker 兼容执行门面
 *
 * R05 过渡阶段由该门面组合 PluginManager 与 TaskCoordinator；
 * Plugin 子系统的所有权、生命周期和跨组件调用统一收口到 PluginManager。
 */

#ifndef DCP_WORKER_WORKER_COMPONENT_H
#define DCP_WORKER_WORKER_COMPONENT_H

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "Plugin/PluginManager.h"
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

/**
 * @class WorkerComponent
 * @brief Worker Plugin 与 Task 子模块的兼容门面
 *
 * Plugin 相关职责全部委托 PluginManager；本类仅保留 R06 前的 Task 组合与协议兼容入口。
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

    /** @brief 获取 PluginRegistrationService（注册到 brpc Server） */
    PluginRegistrationService* GetRegistrationService();

    /** @brief 初始化 SQLite 插件元数据存储 */
    bool InitDatabase(const std::string& databasePath = "data/plugin_runtime.db");

    /** @brief 设置 Plugin 能力变化回调 */
    void SetPluginAlgorithmsChangedCallback(std::function<void()> callback);

    /** @brief 设置允许 Plugin 反连的主机规则 */
    void SetAllowedPluginEndpointHosts(std::vector<std::string> allowedHosts);

    /** @brief 获取所有当前活动插件信息；运行数据库不得覆盖实时目录 */
    std::vector<dcp::v1::PluginInstanceSnapshot> GetPluginsInfo();

    /** @brief 从当前有效租约目录生成 Master 全量快照 */
    std::vector<dcp::v1::PluginInstanceSnapshot> ListLivePluginInfos();

    /** @brief 聚合当前有效实例的能力路由 */
    std::vector<std::string> ListSupportedRouteKeys();
    /** @brief 委托 Plugin 目录原子维护并捕获，再构造能力投影 */
    WorkerPluginProjection CapturePluginProjection();

private:
    /** @brief 将 Plugin 实例移除事件映射为 Task 绑定失败 */
    void HandlePluginRemoved(const PluginRemovedEvent& event);

    /** @brief 为 route_key 选择并固定一个有效 Plugin 实例 */
    std::optional<PluginExecutionTarget> SelectExecutionTarget(const std::string& routeKey);
    /** @brief 向固定实例分发异步执行启动请求 */
    ExecutionStartDispatchResult DispatchStartExecution(const PluginExecutionTarget& target, const std::string& jobId,
                                                        const std::string& payloadJson);
    /** @brief 向固定实例查询异步 Execution 状态 */
    ExecutionQueryResult DispatchGetExecution(const PluginExecutionTarget& target, const std::string& jobId);
    /** @brief 将任务绑定目标转换为精确的 route_key 与 instance_id */
    static PluginRoute ToPluginRoute(const PluginExecutionTarget& target);

    PluginManager m_pluginManager;
    ExecutionCapacity m_executionCapacity;
    std::unique_ptr<TaskCoordinator> m_taskCoordinator;
};

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_COMPONENT_H

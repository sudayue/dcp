/**
 * @file WorkerComponent.h
 * @brief Worker 组件 — 整合插件路由 + 插件注册 + 执行调度
 *
 * Worker 角色核心组件，组合：
 *   - PluginRegistry（plugin_id → 插件实例路由）
 *   - PluginRegService（接收插件注册 RPC）
 *   - brpc Channel 缓存
 *   - Execute（执行入口）
 *
 * 实现 PluginRuntime 接口，可直接注入 WorkerServiceImpl。
 */

#ifndef DCP_WORKER_WORKER_COMPONENT_H
#define DCP_WORKER_WORKER_COMPONENT_H

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <bthread/condition_variable.h>
#include <bthread/mutex.h>

#include "PluginManager/PluginMetadataStore.h"
#include "PluginManager/PluginRegistry.h"
#include "PluginManager/PluginRuntime.h"
#include "Task/TaskCoordinator.h"
#include "plugin_runtime.pb.h"
#include "scheduler.pb.h"

namespace dcp {

class PluginRegistry;
class PluginRegService;

/**
 * @class WorkerComponent
 * @brief Worker 侧插件自注册与执行组件
 *
 * 负责插件自注册管理和执行路由：
 *   1. 启动 PluginRegService 接收插件注册
 *   2. 维护 PluginRegistry（plugin_id → instance route）
 *   3. 管理 brpc Channel 池（endpoint + instance_id → Channel + Stub）
 *   4. 提供 PluginRuntime::Execute() 入口给 WorkerServiceImpl 调用
 *
 */
class WorkerComponent : public PluginRuntime
{
public:
    explicit WorkerComponent(std::size_t maxTasks = 4);
    ~WorkerComponent() override;

    WorkerComponent(const WorkerComponent&) = delete;
    WorkerComponent& operator=(const WorkerComponent&) = delete;

    // ========== 查询 ==========

    /** @brief 检查 plugin_id 是否已注册 */
    bool HasPlugin(const std::string& pluginId) const;

    /** @brief 列出所有已注册的 plugin_id */
    std::vector<std::string> ListPlugins() const;

    /** @brief 获取已注册插件数量 */
    size_t GetPluginCount() const;

    /** @brief 根据 function 名查找对应的 plugin_id */
    std::optional<std::string> FindPluginByFunction(const std::string& function) const;

    /** @brief 根据 catalog id 反向查找 plugin_id */
    std::optional<std::string> FindPluginIdById(int id) const;

    // ========== PluginRuntime 接口 ==========

    /**
     * @brief 执行插件计算
     *
     * 路由目标由 oneof 保证唯一，解析到实例快照后通过 brpc Channel 调用插件进程。
     */
    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;

    /** @brief 列出所有已注册的 function 名 */
    std::vector<std::string> ListAlgorithms() const override;

    /** @brief 清空路由表与缓存的 Channel */
    void StopAll() override;

    /** @brief 启动后台健康探测 bthread（层 3：清理崩溃且永不重注册的插件残留） */
    void StartHealthProbe();

    /** @brief 停止健康探测 bthread 并 join（析构/StopAll 前调用） */
    void StopHealthProbe();

    /** @brief 启动/停止异步 Execution 状态监控 */
    void StartTaskMonitor();
    void StopTaskMonitor();

    /** @brief 创建并查询绑定到固定 Plugin 实例的异步任务 */
    void StartTask(const dcp::v1::StartTaskRequest& request, dcp::v1::StartTaskResponse* response);
    void GetTask(const dcp::v1::GetTaskRequest& request, dcp::v1::GetTaskResponse* response) const;
    void CalculateTask(const dcp::v1::CalculateTaskRequest& request, dcp::v1::CalculateTaskResponse* response);

    std::size_t ActiveTaskCount() const;
    std::size_t MaxTaskCount() const;
    void SetTaskEventCallback(TaskCoordinator::EventCallback callback);
    void SetTaskLoadChangedCallback(TaskCoordinator::LoadChangedCallback callback);

    // ========== 插件管理服务访问 ==========

    /** @brief 获取 PluginRegService（注册到 brpc Server） */
    PluginRegService* GetRegService();

    /** @brief 初始化 SQLite 插件元数据存储 */
    bool InitDatabase(const std::string& databasePath = "data/plugins.db");

    /** @brief 持久化插件信息到 SQLite（RegisterPlugin 成功后调用） */
    void SavePlugin(const std::string& pluginId, int port, const std::string& version, int catalogId,
                    const std::string& modelInfoJson, const std::vector<std::string>& algorithms,
                    const std::string& type = "");

    /** @brief 从 SQLite 删除插件信息（Unregister/Evict 时调用） */
    void DeletePlugin(const std::string& pluginId);

    /** @brief 获取所有当前活动插件信息，并使用持久化元数据补充描述 */
    std::vector<dcp::v1::PluginInfo> GetPluginsInfo() const;

    /** @brief 从当前有效租约目录生成 Master 全量快照 */
    std::vector<dcp::v1::PluginInfo> ListLivePluginInfos() const;

    /** @brief 聚合当前有效实例的能力路由与旧 plugin_id 映射 */
    std::vector<std::string> ListSupportedRouteKeys() const;
    std::vector<std::pair<std::string, std::string>> ListLegacyPluginRoutes() const;

private:
    /**
     * @brief 对指定 plugin_id 执行 RPC 调用
     */
    bool ExecuteByPluginId(const std::string& pluginId, const dcp::plugin::v1::PluginExecuteRequest& request,
                           dcp::plugin::v1::PluginExecuteResponse* response);

    /**
     * @brief 驱逐失效插件（层 2 / 层 3 共用）
     *
     * 从 PluginRegistry、Channel 池中清除该 pluginId，
     * 并经 PluginRegService 的算法变更回调通知 WorkerApp 上报 Master。
     * @return true 发生了清除（路由原先存在）
     */
    bool EvictPlugin(const PluginRoute& route, const char* reason);

    /** @brief 记录反向 RPC 失败，达到连续失败阈值时清理实例 */
    bool RecordPluginHealthFailure(const PluginRoute& route, const char* reason);

    /** @brief 清理注册表已判定过期的租约路由 */
    void HandleExpiredRoutes(const std::vector<PluginRoute>& expiredRoutes);

    /** 健康探测 bthread 入口 */
    static void* HealthProbeRoutine(void* arg);

    /** brpc Channel + Stub 缓存 */
    struct ChannelEntry
    {
        brpc::Channel channel;
        std::unique_ptr<dcp::plugin::v1::PluginRuntimeService_Stub> stub;
    };

    /** 获取或创建到指定插件实例的 Channel */
    std::shared_ptr<ChannelEntry> GetOrCreateChannel(const PluginRoute& route);

    /** 移除指定实例的缓存 Channel（驱逐失效插件时调用） */
    void RemoveChannel(const PluginRoute& route);

    static std::string BuildChannelKey(const PluginRoute& route);

    std::optional<PluginExecutionTarget> SelectExecutionTarget(const std::string& routeKey);
    ExecutionStartDispatchResult DispatchStartExecution(const PluginExecutionTarget& target, const std::string& jobId,
                                                        const std::string& payloadJson);
    ExecutionQueryResult DispatchGetExecution(const PluginExecutionTarget& target, const std::string& jobId);
    static PluginRoute ToPluginRoute(const PluginExecutionTarget& target);

    std::unique_ptr<PluginRegistry> m_registry;
    std::unique_ptr<PluginRegService> m_regService;
    std::unique_ptr<TaskCoordinator> m_taskCoordinator;

    mutable bthread::Mutex m_channelMutex;
    std::unordered_map<std::string, std::shared_ptr<ChannelEntry>> m_channels;

    std::unique_ptr<PluginMetadataStore> m_metadataStore;

    // 健康探测（层 3）
    std::atomic<bool> m_healthProbeRunning{false};
    bool m_healthProbeStarted{false};
    bthread_t m_healthProbeBthread{};
    bthread::Mutex m_healthProbeWaitMutex;           ///< 保护停止通知与周期等待，避免丢失唤醒
    bthread::ConditionVariable m_healthProbeWaitCv;  ///< 停机时唤醒健康探测 bthread
};

}  // namespace dcp

#endif  // DCP_WORKER_WORKER_COMPONENT_H

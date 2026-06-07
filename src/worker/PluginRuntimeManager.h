/**
 * @file PluginRuntimeManager.h
 * @brief brpc 插件进程管理器
 *
 * 每个插件包对应一个 RuntimeState：子进程 + brpc Channel + Stub。
 * 并发：全局算法表与 runtimes 受 m_managerMutex 保护；单个插件的启动/重启/停止
 * 与 client 替换受该插件的 runtime->mutex 保护。restarting/stopping 与 cv
 * 用于在重启或 StopAll 时避免与 Execute 竞态。
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H
#define DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H

#include <bthread/condition_variable.h>
#include <bthread/mutex.h>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <brpc/channel.h>

#include "plugin/PluginConstants.h"
#include "plugin/PluginManifest.h"
#include "plugin/PluginRuntime.h"

namespace dcp {

/**
 * @class PluginRuntimeManager
 * @brief 插件运行时管理器 — 通过子进程 + brpc 管理插件生命周期
 *
 * 负责扫描插件目录、启动插件子进程、完成 Handshake 握手、维护
 * algorithm→runtime 映射，以及 Execute 时的 RPC 调用和重试逻辑。
 *
 * @see PluginRuntime
 * @see PluginProcessLauncher
 */
class PluginRuntimeManager : public PluginRuntime
{
public:
    PluginRuntimeManager();
    ~PluginRuntimeManager() override;

    PluginRuntimeManager(const PluginRuntimeManager&) = delete;
    PluginRuntimeManager& operator=(const PluginRuntimeManager&) = delete;

    /**
     * @brief 覆盖 PluginHost 可执行文件路径（不调用则使用 kPluginHostPath 常量）
     *
     * 仅测试环境需要通过环境变量 DCP_TEST_PLUGIN_HOST_PATH 覆盖安装路径时调用。
     */
    void SetPluginHostPath(const std::string& path);

    /// 扫描 pluginRootDir，启动各插件子进程并完成 Handshake
    bool LoadFromDirectory(const std::string& pluginRootDir) override;

    /// 停止所有插件子进程并释放资源
    void StopAll() override;

    /// 检查是否有插件支持指定算法
    bool HasAlgorithm(const std::string& algorithm) const override;

    /// 返回所有已注册算法名列表（缓存副本）
    std::vector<std::string> ListAlgorithms() const override;

    /// 动态加载单个插件目录（启动子进程 + Handshake）
    bool LoadPlugin(const std::string& pluginDir, PluginInfo* info = nullptr) override;

    /// 动态卸载指定 pluginId 的插件并停止其子进程
    bool UnloadPlugin(const std::string& pluginId) override;

    /// 列出所有已加载插件的运行时信息
    std::vector<PluginInfo> ListLoadedPlugins() const override;
    /**
     * @brief 执行算法计算，先 EnsureRuntimeHealthy；brpc Execute 失败时尝试 RestartRuntime 后重试
     *
     * @param request 算法执行请求
     * @param response 算法执行响应
     * @return true RPC 传输完成（需检查 response），false 传输层失败
     */
    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override;

private:
    struct RuntimeClient
    {
        brpc::Channel channel;
        std::unique_ptr<dcp::plugin::v1::PluginRuntimeService_Stub> stub;
    };

    /**
     * @brief 单个插件实例的运行时状态（须在 runtime->mutex 下修改 pid/client/restarting 等）
     */
    struct RuntimeState
    {
        PluginManifest manifest;
        pid_t pid = -1;
        /**
         * @brief 为 true 时其他线程应在 cv 上等待，避免与重启逻辑交错
         */
        bool restarting = false;
        /**
         * @brief StopAll 等场景下阻止再次拉起
         */
        bool stopping = false;
        bthread::Mutex mutex;
        bthread::ConditionVariable cv;
        std::shared_ptr<RuntimeClient> client;
    };

    /** Launch + BuildClient + Handshake 核心流程，供 LoadFromDirectory 和 RestartRuntime 共用 */
    bool DoLaunchAndHandshake(RuntimeState* runtime);
    /**
     * @brief 根据 manifest 创建 RuntimeState 并完成启动/握手
     */
    std::shared_ptr<RuntimeState> StartRuntime(const PluginManifest& manifest);
    /**
     * @brief 在 m_managerMutex 保护下检查插件 ID 和算法名冲突
     */
    bool HasRuntimeConflictLocked(const PluginManifest& manifest, std::string* error) const;
    /**
     * @brief 在 m_managerMutex 保护下添加 runtime 并刷新算法缓存
     */
    void AddRuntimeLocked(const std::shared_ptr<RuntimeState>& runtime);
    /**
     * @brief 在 m_managerMutex 保护下移除 runtime 并刷新算法缓存
     */
    bool RemoveRuntimeLocked(const std::string& pluginId, std::shared_ptr<RuntimeState>* runtime);
    /**
     * @brief 等待重启结束后停止 runtime
     */
    void StopRuntimeWithWait(const std::shared_ptr<RuntimeState>& runtime, const char* context);
    PluginInfo BuildPluginInfo(const RuntimeState& runtime) const;
    std::shared_ptr<RuntimeClient> BuildClient(const std::string& endpoint) const;
    /**
     * @brief 轮询直至超时，校验 protocol/id/version 及 algorithms 与 manifest 一致
     */
    bool Handshake(RuntimeState* runtime, const std::shared_ptr<RuntimeClient>& client) const;
    /**
     * @brief 进程存活且 client 有效则 true；否则在锁内触发 RestartRuntime
     */
    bool EnsureRuntimeHealthy(RuntimeState* runtime);
    bool RestartRuntime(RuntimeState* runtime);
    void StopRuntimeLocked(RuntimeState* runtime);
    bool ValidateHandshakeAlgorithms(const RuntimeState* runtime,
                                     const dcp::plugin::v1::PluginHandshakeResponse& response) const;

    std::string m_pluginHostPath = kPluginHostPath;  ///< 可通过 SetPluginHostPath 覆盖
    mutable bthread::Mutex m_managerMutex;
    bool m_stopping = false;
    std::vector<std::shared_ptr<RuntimeState>> m_runtimes;
    /**
     * @brief 算法名 -> 拥有该算法的 RuntimeState
     */
    std::unordered_map<std::string, std::shared_ptr<RuntimeState>> m_algorithmIndex;
    /**
     * @brief plugin_id -> RuntimeState（id/plugin_id 路由用，与 algorithmIndex 同步维护）
     */
    std::unordered_map<std::string, std::shared_ptr<RuntimeState>> m_pluginIdIndex;
    /**
     * @brief 缓存的算法名列表，在 LoadFromDirectory/StopAll 时更新，ListAlgorithms 直接返回副本
     */
    std::vector<std::string> m_cachedAlgorithmList;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H

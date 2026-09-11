/**
 * @file PluginHostAppBase.h
 * @brief ModelHost / PluginHost 宿主进程公共生命周期骨架
 */

#ifndef DCP_PLUGINS_CORE_PLUGIN_HOST_APP_BASE_H
#define DCP_PLUGINS_CORE_PLUGIN_HOST_APP_BASE_H

#include <cstddef>
#include <memory>
#include <mutex>
#include <string>

#include "common/Plugin/PluginIdentity.h"
#include "plugins/Core/PluginExecutor.h"
#include "plugins/Core/PluginProcessConfig.h"
#include "PluginShutdown.h"

namespace brpc {
class Server;
}

namespace dcp {

class RegistrationSession;

namespace plugin {

class PluginIdentityResolver;
class PluginRuntime;
class PluginRuntimeV2Adapter;

/**
 * @class PluginHostAppBase
 * @brief 插件宿主进程生命周期骨架
 *
 * 承载 ModelHostApp 与 PluginHostApp 的公共生命周期：
 * 状态机（kStopped→kStarting→kRunning→kStopping）、brpc 服务启动、
 * Worker 注册会话与失败逆序回滚。宿主差异经子类钩子表达：
 * - LoadExecutorLocked：加载各自执行器（模型包 / IPlugin 包）；
 * - OnServerStartedLocked / OnResetExtrasLocked：宿主特有扩展点
 *   （如 PluginHost 的 startup_notify_fd 上报与清理）；
 * - HostDisplayName：日志显示名。
 */
class PluginHostAppBase
{
public:
    bool Start();
    bool Stop();
    bool RunUntilAskedToQuit();
    std::shared_ptr<PluginShutdown> ShutdownSignal() const { return m_shutdown; }

protected:
    PluginHostAppBase(PluginProcessConfig processConfig);
    /// 非 protected 虚析构：宿主均以具体类型持有，禁止经基类指针删除
    ~PluginHostAppBase();

    PluginHostAppBase(const PluginHostAppBase&) = delete;
    PluginHostAppBase& operator=(const PluginHostAppBase&) = delete;

    /// 宿主组件集：LoadExecutorLocked 填充执行器，其余由基类组装并管理生命周期
    struct SharedComponents
    {
        std::unique_ptr<PluginIdentityResolver> resolver;
        std::unique_ptr<PluginRuntime> runtime;
        std::unique_ptr<PluginRuntimeV2Adapter> runtimeV2;
        std::shared_ptr<brpc::Server> server;
        std::unique_ptr<RegistrationSession> registrationSession;
    };

    /// 启动摘要：供注册会话与启动日志使用
    struct StartupInfo
    {
        PluginInfo plugin;
        std::string instanceId;
        std::string routeKey;
        std::string version;
    };

    /// LoadExecutorLocked 的产出：执行器与其能力声明（maxRunning/maxQueued 为包内声明值，
    /// config 对应字段为 0 时由基类回退到该值）
    struct LoadedExecutor
    {
        std::unique_ptr<PluginExecutor> executor;
        std::string version;
        std::size_t maxRunning = 1;
        std::size_t maxQueued = 64;
        std::size_t maxPayloadBytes = 16 * 1024 * 1024;
        /// 包内声明的结果字节上限；0 表示执行器无声明，沿用运行时默认（64MB）
        std::size_t maxResultBytes = 0;
        /// 包内声明的执行超时毫秒数；0 表示执行器无声明，沿用运行时默认（120s）
        int executionTimeoutMs = 0;
    };

    /** @brief 加载宿主执行器并填写能力声明（持锁调用，失败返回 false 且自行记日志） */
    virtual bool LoadExecutorLocked(const PluginProcessConfig& config, LoadedExecutor* loaded) = 0;

    /** @brief brpc 服务启动成功后的宿主扩展点，失败触发整链回滚（默认无操作） */
    virtual bool OnServerStartedLocked() { return true; }

    /** @brief ResetLocked 末尾的宿主扩展清理（默认无操作） */
    virtual void OnResetExtrasLocked() {}

    /** @brief 日志显示名（如 "ModelHost" / "PluginHost"） */
    virtual const char* HostDisplayName() const = 0;

    PluginProcessConfig m_processConfig;
    SharedComponents m_components;
    mutable std::mutex m_mutex;

private:
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    bool BuildRuntimeLocked(StartupInfo* info);
    bool StartServerLocked();
    void StartRegistrationLocked(const StartupInfo& info);
    bool ResetLocked();

    State m_state = State::kStopped;
    bool m_serverStarted = false;
    bool m_cleanupSucceeded = true;
    std::shared_ptr<PluginShutdown> m_shutdown = std::make_shared<PluginShutdown>();
};

}  // namespace plugin
}  // namespace dcp

#endif  // DCP_PLUGINS_CORE_PLUGIN_HOST_APP_BASE_H

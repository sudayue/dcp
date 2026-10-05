/**
 * @file StandaloneApp.h
 * @brief 单机模式组合根
 *
 * Standalone 不再维护本地 Task 旁路；它只组合正式 MasterApp 与 WorkerApp，
 * 所有作业经过正式 localhost Worker v3 执行链路。
 */

#ifndef DCP_STANDALONE_APP_STANDALONE_APP_H
#define DCP_STANDALONE_APP_STANDALONE_APP_H

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "master/App/MasterApp.h"
#include "plugin/PluginConstants.h"

namespace dcp {

inline constexpr int kDefaultStandalonePort = 8710;
inline constexpr int kDefaultStandaloneWorkerControlPort = 8711;
inline constexpr const char* kDefaultStandaloneWorkerEndpoint = "127.0.0.1:8720";
inline constexpr const char* kDefaultStandalonePluginRuntimeDatabasePath = "data/plugin_runtime.db";
inline constexpr int kDefaultStandaloneWorkerMaxConcurrency = 4;

class MasterApp;
class WorkerApp;

class StandaloneApp
{
public:
    struct Options
    {
        MasterInitConfig masterConfig;  ///< 与分布式模式共用结果容量和保留合同
        HttpServerOptions http;
        int port = kDefaultStandalonePort;                              ///< Master 北向 HTTP 端口
        int workerControlPort = kDefaultStandaloneWorkerControlPort;    ///< Master 南向控制端口
        std::string workerEndpoint = kDefaultStandaloneWorkerEndpoint;  ///< localhost 固定 Worker endpoint
        std::string pluginRuntimeDatabasePath = kDefaultStandalonePluginRuntimeDatabasePath;
        std::size_t workerMaxInputBytes = 16 * 1024 * 1024;
        int workerMaxConcurrency = kDefaultStandaloneWorkerMaxConcurrency;
        std::vector<std::string> allowedPluginEndpointHosts;
        std::int64_t pluginHeartbeatTimeoutMs = kDefaultPluginHeartbeatTimeoutMs;
        std::function<void()> beforeStopDrain;       ///< 测试停止屏障；不得重入生命周期操作
        std::function<bool()> failAfterMasterStart;  ///< 测试启动回滚注入
    };

    StandaloneApp();
    explicit StandaloneApp(Options options);
    ~StandaloneApp();

    StandaloneApp(const StandaloneApp&) = delete;
    StandaloneApp& operator=(const StandaloneApp&) = delete;

    /** @brief 等待上一代真正排空后启动；失败回滚后允许重新启动。 */
    bool Start();
    void RunUntilAskedToQuit();
    /** @brief 并发调用等待各自观察到的一代排空，不会停止随后启动的新一代。 */
    void Stop();

private:
    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping
    };
    Options m_options;
    std::mutex m_lifecycleMutex;
    std::condition_variable m_lifecycleCondition;
    State m_state = State::kStopped;
    std::uint64_t m_generation = 0;
    std::uint64_t m_drainedGeneration = 0;
    std::atomic<bool> m_started{false};
    std::unique_ptr<MasterApp> m_master;
    std::unique_ptr<WorkerApp> m_worker;
};

}  // namespace dcp

#endif  // DCP_STANDALONE_APP_STANDALONE_APP_H

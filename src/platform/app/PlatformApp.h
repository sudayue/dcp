/** @file PlatformApp.h
 * @brief 统一节点组合根，直接装配控制与执行能力，不组合旧进程 App。
 */
#ifndef DCP_PLATFORM_APP_PLATFORM_APP_H
#define DCP_PLATFORM_APP_PLATFORM_APP_H

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "rpc/http/HttpServer.h"
#include "rpc/node/MasterSessionOptions.h"
#include "runtime/job/JobOptions.h"
#include "runtime/job/JobResultStore.h"
#include "runtime/node/WorkerOptions.h"
#include "runtime/projection/RuntimeDbOptions.h"
#include "runtime/task/TaskCoordinator.h"

namespace dcp {
class SubtaskClient;

enum class PlatformRole
{
    kCombined,
    kControl,
    kExecution,
};

/** @brief 启动故障观察边界；仅用于验证每个已启动能力的逆序回滚。 */
enum class PlatformStartStage
{
    kPluginDirectory,
    kTaskService,
    kControl,
    kRpc,
    kRegistration,
    kHttp,
    kReady,
};

struct PlatformRpcOptions
{
    int connectTimeoutMs = 3000;
    int rpcTimeoutMs = 120000;
    std::chrono::milliseconds probeTimeout{3000};
};

struct PlatformOptions
{
    PlatformRole role = PlatformRole::kCombined;
    std::string rpcEndpoint = "127.0.0.1:8720";
    std::string controlEndpoint;
    std::string nodeName = "platform";
    int httpPort = 8710;
    std::size_t rpcThreads = 4;
    std::size_t maxLiveSessions = 64;
    std::size_t maxInputBytes = 16 * 1024 * 1024;
    std::filesystem::path temporaryDataDirectory = "data/platform_data";
    std::size_t maxTemporaryDataBytes = 1024 * 1024 * 1024;
    std::vector<std::string> allowedPluginEndpointHosts;
    std::chrono::milliseconds pluginHeartbeatTimeout{15000};
    PlatformRpcOptions pluginRpc;
    PlatformRpcOptions nodeRpc = {3000, 120000, std::chrono::milliseconds(1000)};
    HttpServerOptions http;
    JobRegistryOptions jobs = [] {
        JobRegistryOptions value;
        value.resultRetention = std::chrono::hours(1);
        value.tombstoneRetention = std::chrono::minutes(10);
        return value;
    }();
    JobResultStoreOptions results = [] {
        JobResultStoreOptions value;
        value.directory = "data/job_results";
        value.maxResultBytes = 256 * 1024 * 1024;
        return value;
    }();
    JobServiceOptions dispatch = [] {
        JobServiceOptions value;
        value.executor.maxInflight = 1;
        return value;
    }();
    WorkerServiceOptions nodes;
    MasterSessionPolicy registration;
    std::vector<TaskDependencyPolicy> taskDependencies;
    TaskCoordinatorOptions taskLimits;
    std::chrono::milliseconds shutdownTimeout{5000};
    RuntimeDbOptions projection = {"data/platform_runtime.db", "platform"};
    /// 排空前的生命周期观察点；锁外调用，不能等待本 App 的 Start/Stop。
    std::function<void()> beforeStopDrain;
    /// 启动边界注入；不能重入本 App 的查询、Start、Close 或 Stop。
    std::function<bool(PlatformStartStage)> failStartStage;
};

/** @brief 校验角色及各角色真正使用的配置；失败抛出 std::invalid_argument。 */
void ValidatePlatformOptions(const PlatformOptions& options);
PlatformOptions LoadPlatformOptions(const std::filesystem::path& path);

/** @brief 串行生命周期和失败回滚；关闭入口后先排空借用，再逆序释放组件。 */
class PlatformApp final
{
public:
    explicit PlatformApp(PlatformOptions options = {});
    ~PlatformApp();
    PlatformApp(const PlatformApp&) = delete;
    PlatformApp& operator=(const PlatformApp&) = delete;
    bool Start(std::string& error);
    /** @brief 启动失败记录诊断；需要处理具体原因时使用拥有 error 的重载。 */
    bool Start();
    /** @brief 撤销新任务准入及 HTTP 就绪，保留控制/注册 RPC 到 Stop 排空。
     * Close 后 Start 返回失败；必须先 Stop 排空再启动新一代。
     */
    void Close();
    /** @brief 关闭准入并等待真实排空；失败保留组件与状态监听并拒绝重启，可以稍后重试。
     * 禁止从完成回调或排空观察点等待自身；析构前必须排空，无法排空时失败退出保障阻止提前销毁。
     */
    bool Stop();
    bool RunUntilAskedToQuit();
    bool IsRunning() const;
    std::string InstanceId() const;
    /** @brief combined 本地执行不经过节点间 loopback RPC；返回实际本地派发数。 */
    std::uint64_t LocalDispatchCount() const;
    bool IsNodeRegistered(const std::string& endpoint) const;
    std::size_t PluginChannelCount() const;
    /** @brief 执行节点仍保留的准确scope与实际退出事实，供运维读取。 */
    std::vector<execution_contract::ExecutionState> ExecutionStates() const;

private:
    friend class PlatformAppTestPeer;
    // 集成测试通过内部借用制造实际客户端尾部，不向正式配置增加任意注入端口。
    SubtaskClient& ChildProxy();
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_APP_PLATFORM_APP_H

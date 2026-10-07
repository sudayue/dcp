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

#include "master/Http/HttpServer.h"
#include "master/Job/JobOptions.h"
#include "master/Job/JobResultStore.h"
#include "master/Runtime/RuntimeDbOptions.h"
#include "master/Worker/WorkerOptions.h"
#include "worker/Master/MasterSessionOptions.h"

namespace dcp {

enum class PlatformRole
{
    kCombined,
    kControl,
    kExecution,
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
    std::vector<std::string> allowedPluginEndpointHosts;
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
    RuntimeDbOptions projection = {"data/platform_runtime.db", "platform"};
    /// 排空前的生命周期观察点；锁外调用，不能等待本 App 的 Start/Stop。
    std::function<void()> beforeStopDrain;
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
    /** @brief 关闭准入并等待真实排空；不得从本节点的完成回调或排空观察点内等待自身。 */
    void Stop();
    void RunUntilAskedToQuit();
    bool IsRunning() const;
    std::string InstanceId() const;
    /** @brief combined 本地执行不经过节点间 loopback RPC；返回实际本地派发数。 */
    std::uint64_t LocalDispatchCount() const;

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace dcp
#endif  // DCP_PLATFORM_APP_PLATFORM_APP_H

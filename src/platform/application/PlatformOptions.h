#ifndef DCP_PLATFORM_APPLICATION_PLATFORM_OPTIONS_H
#define DCP_PLATFORM_APPLICATION_PLATFORM_OPTIONS_H
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "api/HttpServerOptions.h"
#include "job/JobOptions.h"
#include "job/JobResultStore.h"
#include "node/NodeControlClientOptions.h"
#include "node/NodeOptions.h"
#include "projection/RuntimeDbOptions.h"
#include "task/TaskCoordinatorOptions.h"

namespace dcp::memory {
class MemoryBudget;
}
namespace dcp {
class YamlReader;
/// 进程启动时隔离的必要通信空间；校验与实际预算装配共用，不能由请求覆盖。
inline constexpr std::size_t kPlatformTransferReserveBytes = 16 * 1024 * 1024;
enum class PlatformRole
{
    kCombined,
    kControl,
    kExecution,
};

/** @brief 角色包含控制能力时返回 true；配置校验与组件装配共用此规则。 */
constexpr bool HasControl(PlatformRole role) noexcept
{
    return role == PlatformRole::kCombined || role == PlatformRole::kControl;
}

/** @brief 角色包含执行能力时返回 true；未知角色不获得任何能力。 */
constexpr bool HasExecution(PlatformRole role) noexcept
{
    return role == PlatformRole::kCombined || role == PlatformRole::kExecution;
}

/** @brief 启动故障观察边界；仅用于验证每个已启动能力的逆序回滚。 */
enum class PlatformStartStage
{
    kBindings,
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
    /// 建立连接的最长等待，单位毫秒。
    int connectTimeout = 3000;
    /// 单次控制 RPC 期限，单位毫秒。
    int rpcTimeout = 120000;
    std::chrono::milliseconds probeTimeout{3000};
};

struct PlatformOptions
{
    /// 部署者显式选择的进程 H/M；运行期间固定，不进入单次业务请求或线上协议。
    std::size_t memoryMaxBytes = 0;
    std::size_t managedMemoryBytes = 0;
    std::shared_ptr<memory::MemoryBudget> memoryBudget;
    /// YAML 只覆盖部署位置、进程 H/M 和用户选择；其他期限与资源策略由代码维护。
    PlatformRole role = PlatformRole::kCombined;
    std::string rpcEndpoint = "127.0.0.1:8720";
    std::string controlEndpoint;
    std::string logFile = "logs/platform.log";
    int httpPort = 8710;
    std::size_t rpcThreads = 4;
    std::size_t maxLiveSessions = 64;
    std::size_t maxActiveExecutions = 4;  ///< 本执行节点统一活动上限，与存活任务记录数分开。
    /// 单次任务输入上限，单位字节。
    std::size_t maxInputSize = 64 * 1024 * 1024;
    std::filesystem::path payloadDirectory = "data/cache";
    /// 本地载荷缓存容量，单位字节。
    std::size_t maxPayloadCacheSize = 1024 * 1024 * 1024;
    std::vector<std::string> allowedPluginEndpointHosts;
    std::chrono::milliseconds pluginHeartbeatTimeout{15000};
    PlatformRpcOptions nodeRpc = {3000, 120000, std::chrono::milliseconds(1000)};
    HttpServerOptions http;
    std::chrono::milliseconds invocationTimeout{120000};
    JobRegistryOptions jobs = [] {
        JobRegistryOptions value;
        value.resultRetention = std::chrono::hours(1);
        value.tombstoneRetention = std::chrono::minutes(10);
        return value;
    }();
    JobResultStoreOptions results = [] {
        JobResultStoreOptions value;
        value.directory = "result";
        value.maxFileSize = 256 * 1024 * 1024;
        value.retentionMode = storage::FileRetentionMode::kPersistent;
        return value;
    }();
    JobServiceOptions dispatch = [] {
        JobServiceOptions value;
        value.maxPayloadSize = kMaxHttpInputBytes;
        return value;
    }();
    NodeServiceOptions nodes;
    NodeSessionPolicy registration;
    NodeControlClientOptions nodeControlRpc;
    TaskCoordinatorOptions taskLimits;
    std::chrono::milliseconds shutdownTimeout{5000};
    RuntimeDbOptions projection = {kDefaultRuntimeDbPath, "platform"};
    /// 排空前的生命周期观察点；锁外调用，不能等待本 App 的 Start/Stop。
    std::function<void()> beforeStopDrain;
    /// 启动边界注入；不能重入本 App 的查询、Start、Close 或 Stop。
    std::function<bool(PlatformStartStage)> failStartStage;
};

/** @brief 校验角色及各角色真正使用的配置；失败抛出 std::invalid_argument。 */
void ValidatePlatformOptions(const PlatformOptions& options);
/** @brief 读取部署地址、路径及插件端点选择；内部策略不从 YAML 读取，不校验最终组合。
 * @throws std::invalid_argument 部署块或角色无效。
 * @throws std::runtime_error 文件不可读或已支持字段的类型错误。
 * @note 完成覆盖后，由 PlatformApp 或独立配置命令校验最终配置。
 */
PlatformOptions LoadPlatformOptions(const std::filesystem::path& path);
/** @brief 读取内存候选配置，复用正式部署解析规则；调用者负责最终组合校验，不开启服务。 */
PlatformOptions LoadPlatformOptions(const YamlReader& reader);

}  // namespace dcp
#endif

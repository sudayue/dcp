#include <chrono>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <utility>

#include "PlatformOptions.h"
#include "contracts/ValueFormat.h"
#include "infra/config/YamlReader.h"
#include "infra/net/Endpoint.h"

namespace dcp {
namespace {
void ValidateReceiveTimeout(std::chrono::milliseconds receiveTimeout)
{
    if (receiveTimeout.count() <= 0 || receiveTimeout.count() > std::numeric_limits<int>::max()) {
        throw std::invalid_argument("platform.http.receive_timeout 必须为有效的正 int 毫秒数");
    }
}
}  // namespace

void ValidatePlatformOptions(const PlatformOptions& options)
{
    if (options.shutdownTimeout.count() <= 0 || options.taskLimits.maxRootTrees == 0 ||
        options.taskLimits.maxTaskRecords == 0 || options.taskLimits.maxComputeInvocations == 0) {
        throw std::invalid_argument("任务树、全局记录与Compute信用必须为正数");
    }
    if (!HasControl(options.role) && !HasExecution(options.role)) {
        throw std::invalid_argument("Platform 角色无效");
    }
    const auto endpoint = net::RequireFixed("Platform RPC endpoint", options.rpcEndpoint);
    if (options.logFile.empty() || options.rpcThreads < 4 || options.rpcThreads > 1024 ||
        options.maxLiveSessions == 0 ||
        options.maxLiveSessions > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        options.maxInputSize == 0 || options.maxInputSize > 256 * 1024 * 1024 || options.payloadDirectory.empty() ||
        options.maxPayloadCacheSize < options.maxInputSize ||
        options.maxPayloadCacheSize > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Platform 日志位置、线程、会话或输入容量无效");
    }
    if (HasControl(options.role) && (options.httpPort <= 0 || options.httpPort > 65535)) {
        throw std::invalid_argument("Platform HTTP 端口无效");
    }
    if (HasControl(options.role)) {
        std::unordered_set<std::string> dependencyRoots;
        for (const auto& policy : options.taskDependencies) {
            if (!IsValidIdentifier(policy.root) || !dependencyRoots.insert(policy.root).second ||
                policy.dependencies.size() > 128) {
                throw std::invalid_argument("任务依赖的插件重复或依赖数量过多");
            }
            std::unordered_set<std::string> plugins{policy.root};
            for (const auto& dependency : policy.dependencies) {
                if (!IsValidIdentifier(dependency) || !plugins.insert(dependency).second) {
                    throw std::invalid_argument("Internal 依赖必须是不同插件的逻辑 ID");
                }
            }
        }
        const auto& channel = options.nodeRpc;
        if (channel.connectTimeout <= 0 || channel.rpcTimeout <= 0 || channel.probeTimeout.count() <= 0 ||
            channel.probeTimeout.count() > std::numeric_limits<int>::max()) {
            throw std::invalid_argument("platform.node_rpc 超时必须为有效的正 int 毫秒数");
        }
        if (endpoint.port == options.httpPort) {
            throw std::invalid_argument("HTTP 和 RPC 不能使用同一个端口");
        }
        const auto& jobs = options.jobs;
        const auto maxRetention = std::chrono::hours(24 * 365);
        const auto& results = options.results;
        const auto& dispatch = options.dispatch;
        const auto& executor = dispatch.executor;
        const auto& http = options.http;
        ValidateReceiveTimeout(http.receiveTimeout);
        if (jobs.resultRetention.count() <= 0 || jobs.resultRetention > maxRetention ||
            jobs.failureRetention.count() <= 0 || jobs.failureRetention > maxRetention ||
            jobs.tombstoneRetention.count() <= 0 || jobs.tombstoneRetention > maxRetention ||
            options.invocationTimeout.count() <= 0 ||
            options.invocationTimeout.count() > std::numeric_limits<int>::max() || jobs.maxAdmittedJobs == 0 ||
            jobs.maxErrorMessageSize == 0 || jobs.maxDiagnosticSize == 0 || jobs.cleanupBatchSize == 0 ||
            results.directory.empty() || results.maxTotalSize == 0 || results.maxFileSize == 0 ||
            results.maxFileSize > results.maxTotalSize ||
            results.maxFileSize > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            results.maxReaders == 0 || dispatch.sweepInterval.count() <= 0 || executor.maxInflight == 0 ||
            executor.queueCapacity == 0 || executor.queueMaxPayloadSize < dispatch.maxPayloadSize ||
            dispatch.maxPayloadSize == 0 || dispatch.maxPayloadSize > http.payloadMaxLength ||
            http.maxConcurrency == 0 ||
            http.maxConcurrency > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            http.listenAddress.empty() || http.payloadMaxLength == 0 ||
            http.payloadMaxLength > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            http.maxBufferedPayloadSize < http.payloadMaxLength ||
            http.maxBufferedPayloadSize > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            options.projection.dbPath.empty()) {
            throw std::invalid_argument("Platform 控制能力的期限、存储、队列或 HTTP 预算无效");
        }
        if (http.idleTimeout.count() <= 0 || http.idleTimeout.count() > std::numeric_limits<int>::max() ||
            http.idleTimeout.count() % 1000 != 0) {
            throw std::invalid_argument("platform.http.idle_timeout 必须为正 int 毫秒数，且为整数秒");
        }
        if (http.downloadTimeout.count() <= 0 || http.downloadTimeout.count() > std::numeric_limits<int>::max()) {
            throw std::invalid_argument("platform.http.download_timeout 必须为有效的正 int 毫秒数");
        }
    }
    if (options.role == PlatformRole::kExecution) {
        net::RequireFixed("Platform control endpoint", options.controlEndpoint);
        if (options.controlEndpoint == options.rpcEndpoint) {
            throw std::invalid_argument("execution 节点的控制地址不能指向自身");
        }
    }
    if (HasControl(options.role) &&
        (options.nodes.heartbeatTimeout.count() <= 0 || options.nodes.expirySweepInterval.count() <= 0 ||
         options.nodes.expirySweepInterval.count() > std::numeric_limits<int>::max())) {
        throw std::invalid_argument("节点租约与扫描间隔必须为有效的正毫秒数");
    }
    if (options.role == PlatformRole::kCombined &&
        options.nodes.heartbeatTimeout <= options.registration.heartbeatInterval) {
        throw std::invalid_argument("本机节点租约须长于实际登记心跳间隔");
    }
    if (options.role == PlatformRole::kExecution) {
        ValidateNodeControlClientOptions(options.nodeControlRpc);
    }
    if (HasExecution(options.role)) {
        if (options.registration.heartbeatInterval.count() <= 0 || options.nodeRpc.rpcTimeout <= 0) {
            throw std::invalid_argument("节点登记心跳与任务 RPC 期限必须大于零");
        }
        if (options.pluginHeartbeatTimeout.count() <= 0) {
            throw std::invalid_argument("插件租约必须为正数");
        }
    }
}

PlatformOptions LoadPlatformOptions(const std::filesystem::path& path)
{
    return LoadPlatformOptions(YamlReader(path));
}

PlatformOptions LoadPlatformOptions(const YamlReader& reader)
{
    if (!reader.Has("platform") || !reader.Get<YAML::Node>("platform").IsMap()) {
        throw std::invalid_argument("统一节点必须使用 platform 部署配置块");
    }
    PlatformOptions options;
    const auto role = reader.GetOr<std::string>("platform.role", "combined");
    if (role == "control") {
        options.role = PlatformRole::kControl;
    } else if (role == "execution") {
        options.role = PlatformRole::kExecution;
    } else if (role != "combined") {
        throw std::invalid_argument("platform.role 必须为 combined/control/execution");
    }
    reader.Fill("platform.rpc_endpoint", options.rpcEndpoint);
    reader.Fill("platform.control_endpoint", options.controlEndpoint);
    reader.Fill("platform.http_port", options.httpPort);
    reader.Fill("platform.log_file", options.logFile);
    auto payloadDirectory = options.payloadDirectory.string();
    reader.Fill("platform.payload_directory", payloadDirectory);
    options.payloadDirectory = std::move(payloadDirectory);
    reader.Fill("platform.allowed_plugin_endpoint_hosts", options.allowedPluginEndpointHosts);
    if (reader.Contains("platform.task_dependencies")) {
        const auto entries = reader.Get<YAML::Node>("platform.task_dependencies");
        if (!entries.IsSequence() || entries.size() > 128) {
            throw std::invalid_argument("platform.task_dependencies 必须是最多128项的列表");
        }
        for (const auto& entry : entries) {
            if (!entry.IsMap() || !entry["plugin_id"].IsScalar() || !entry["dependencies"].IsSequence()) {
                throw std::invalid_argument("Internal 依赖须包含 plugin_id 与插件 ID 列表 dependencies");
            }
            TaskDependencyPolicy policy{entry["plugin_id"].as<std::string>(), {}};
            for (const auto& dependency : entry["dependencies"]) {
                if (!dependency.IsScalar()) {
                    throw std::invalid_argument("Internal 依赖只声明插件 ID，不接受精确发布");
                }
                policy.dependencies.emplace_back(dependency.as<std::string>());
            }
            options.taskDependencies.push_back(std::move(policy));
        }
    }
    auto projectionPath = options.projection.dbPath.string();
    reader.Fill("platform.projection_path", projectionPath);
    options.projection.dbPath = std::move(projectionPath);
    auto resultDirectory = options.results.directory.string();
    reader.Fill("platform.results.directory", resultDirectory);
    options.results.directory = std::move(resultDirectory);
    reader.Fill("platform.http.listen_address", options.http.listenAddress);
    ValidatePlatformOptions(options);
    return options;
}

}  // namespace dcp

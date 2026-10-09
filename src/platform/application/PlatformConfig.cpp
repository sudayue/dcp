#include <chrono>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_set>

#include "PlatformApp.h"
#include "execution/PluginClient.h"
#include "infra/config/YamlReader.h"
#include "infra/net/Endpoint.h"

namespace dcp {
namespace {
bool HasControl(PlatformRole role)
{
    return role == PlatformRole::kCombined || role == PlatformRole::kControl;
}
bool HasExecution(PlatformRole role)
{
    return role == PlatformRole::kCombined || role == PlatformRole::kExecution;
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
    if (options.nodeName.empty() || options.nodeName.size() > 128 || options.rpcThreads < 4 ||
        options.rpcThreads > 1024 || options.maxLiveSessions == 0 ||
        options.maxLiveSessions > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        options.maxInputBytes == 0 || options.maxInputBytes > 256 * 1024 * 1024 ||
        options.temporaryDataDirectory.empty() || options.maxTemporaryDataBytes < options.maxInputBytes ||
        options.maxTemporaryDataBytes > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Platform 名称、线程、会话或输入容量无效");
    }
    if (HasControl(options.role) && (options.httpPort <= 0 || options.httpPort > 65535)) {
        throw std::invalid_argument("Platform HTTP 端口无效");
    }
    if (HasControl(options.role)) {
        std::unordered_set<std::string> dependencyRoots;
        for (const auto& policy : options.taskDependencies) {
            const auto validRelease = [](const execution_contract::ExecutionTarget& release) {
                return IsValidPluginId(release.pluginId) && IsValidPluginVersion(release.version) &&
                       IsValidPackageDigest(release.packageDigest);
            };
            const auto key = policy.root.pluginId + ":" + policy.root.version + ":" + policy.root.packageDigest;
            if (!validRelease(policy.root) || !dependencyRoots.insert(key).second || policy.dependencies.size() > 128) {
                throw std::invalid_argument("任务依赖的根发布重复、非法或依赖数量过多");
            }
            std::unordered_set<std::string> plugins{policy.root.pluginId};
            for (const auto& dependency : policy.dependencies) {
                if (!validRelease(dependency) || !plugins.insert(dependency.pluginId).second) {
                    throw std::invalid_argument("任务依赖必须是不同插件的精确发布");
                }
            }
        }
        const auto& channel = options.nodeRpc;
        if (channel.connectTimeoutMs <= 0 || channel.rpcTimeoutMs <= 0 || channel.probeTimeout.count() <= 0 ||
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
        if (jobs.resultRetention.count() <= 0 || jobs.resultRetention > maxRetention ||
            jobs.failureRetention.count() <= 0 || jobs.failureRetention > maxRetention ||
            jobs.tombstoneRetention.count() <= 0 || jobs.tombstoneRetention > maxRetention ||
            jobs.maxAdmittedJobs == 0 || jobs.maxErrorMessageBytes == 0 || jobs.maxDiagnosticBytes == 0 ||
            jobs.cleanupBatchSize == 0 || results.directory.empty() || results.maxTotalBytes == 0 ||
            results.maxResultBytes == 0 || results.maxResultBytes > results.maxTotalBytes ||
            results.maxResultBytes > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
            results.maxDownloads == 0 || dispatch.sweepInterval.count() <= 0 || executor.maxInflight == 0 ||
            executor.queueCapacity == 0 || executor.queueMaxPayloadBytes < dispatch.maxPayloadBytes ||
            dispatch.maxPayloadBytes == 0 || dispatch.maxPayloadBytes > http.payloadMaxLength ||
            http.workerThreads == 0 || http.listenAddress.empty() || http.maxQueuedRequests == 0 ||
            http.payloadMaxLength == 0 || http.maxBufferedPayloadBytes < http.payloadMaxLength ||
            http.listenReadyTimeout.count() <= 0 || options.projection.dbPath.empty()) {
            throw std::invalid_argument("Platform 控制能力的期限、存储、队列或 HTTP 预算无效");
        }
    }
    if (options.role == PlatformRole::kExecution) {
        net::RequireFixed("Platform control endpoint", options.controlEndpoint);
        if (options.controlEndpoint == options.rpcEndpoint) {
            throw std::invalid_argument("execution 节点的控制地址不能指向自身");
        }
    }
    if (HasControl(options.role) && options.nodes.heartbeatTimeout <= std::chrono::seconds(1)) {
        throw std::invalid_argument("节点租约须长于本地心跳间隔");
    }
    if (options.role == PlatformRole::kExecution) {
        ValidateNodeControlClientOptions(options.nodeControlRpc);
        if (options.registration.heartbeatInterval.count() <= 0) {
            throw std::invalid_argument("节点登记心跳间隔必须大于零");
        }
    }
    if (HasExecution(options.role)) {
        PluginClientOptions client;
        client.connectTimeoutMs = options.pluginRpc.connectTimeoutMs;
        client.rpcTimeoutMs = options.pluginRpc.rpcTimeoutMs;
        client.probeTimeout = options.pluginRpc.probeTimeout;
        if (client.probeTimeout.count() <= 0 || client.probeTimeout.count() > std::numeric_limits<int>::max()) {
            throw std::invalid_argument("platform.plugin_rpc.probe_timeout_ms 必须为有效的正 int 毫秒数");
        }
        ValidatePluginClientOptions(client);
        if (options.pluginHeartbeatTimeout.count() <= 0) {
            throw std::invalid_argument("插件租约必须为正数");
        }
    }
}

PlatformOptions LoadPlatformOptions(const std::filesystem::path& path)
{
    YamlReader reader(path);
    if (!reader.Contains("platform") || reader.Contains("master") || reader.Contains("worker") ||
        reader.Contains("standalone")) {
        throw std::invalid_argument("统一节点必须使用 platform 配置块，不能混用旧进程配置");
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
    reader.Fill("platform.node_name", options.nodeName);
    reader.Fill("platform.http_port", options.httpPort);
    reader.Fill("platform.rpc_threads", options.rpcThreads);
    reader.Fill("platform.max_live_sessions", options.maxLiveSessions);
    reader.Fill("platform.tasks.max_root_trees", options.taskLimits.maxRootTrees);
    reader.Fill("platform.tasks.max_records", options.taskLimits.maxTaskRecords);
    reader.Fill("platform.tasks.max_compute_inflight", options.taskLimits.maxComputeInvocations);
    reader.Fill("platform.max_input_bytes", options.maxInputBytes);
    std::string temporaryDirectory = options.temporaryDataDirectory.string();
    reader.Fill("platform.temporary_data_directory", temporaryDirectory);
    options.temporaryDataDirectory = std::move(temporaryDirectory);
    reader.Fill("platform.max_temporary_data_bytes", options.maxTemporaryDataBytes);
    reader.Fill("platform.allowed_plugin_endpoint_hosts", options.allowedPluginEndpointHosts);
    if (reader.Contains("platform.task_dependencies")) {
        const auto entries = reader.Get<YAML::Node>("platform.task_dependencies");
        if (!entries.IsSequence() || entries.size() > 128) {
            throw std::invalid_argument("platform.task_dependencies 必须是最多128项的列表");
        }
        const auto readRelease = [](const YAML::Node& value) {
            return execution_contract::ExecutionTarget{
                value["plugin_id"].as<std::string>(), value["version"].as<std::string>(),
                value["package_digest"].as<std::string>()
            };
        };
        for (const auto& entry : entries) {
            TaskDependencyPolicy policy;
            policy.root = readRelease(entry["root"]);
            const auto dependencies = entry["dependencies"];
            if (!dependencies.IsSequence()) {
                throw std::invalid_argument("任务依赖 dependencies 必须是列表");
            }
            for (const auto& dependency : dependencies) {
                policy.dependencies.push_back(readRelease(dependency));
            }
            options.taskDependencies.push_back(std::move(policy));
        }
    }
    const auto fillMilliseconds = [&reader](const std::string& key, std::chrono::milliseconds& duration) {
        auto milliseconds = duration.count();
        reader.Fill(key, milliseconds);
        duration = std::chrono::milliseconds(milliseconds);
    };
    fillMilliseconds("platform.plugin_heartbeat_timeout_ms", options.pluginHeartbeatTimeout);
    fillMilliseconds("platform.shutdown_timeout_ms", options.shutdownTimeout);
    reader.Fill("platform.plugin_rpc.connect_timeout_ms", options.pluginRpc.connectTimeoutMs);
    reader.Fill("platform.plugin_rpc.timeout_ms", options.pluginRpc.rpcTimeoutMs);
    fillMilliseconds("platform.plugin_rpc.probe_timeout_ms", options.pluginRpc.probeTimeout);
    reader.Fill("platform.node_rpc.connect_timeout_ms", options.nodeRpc.connectTimeoutMs);
    reader.Fill("platform.node_rpc.timeout_ms", options.nodeRpc.rpcTimeoutMs);
    fillMilliseconds("platform.node_rpc.probe_timeout_ms", options.nodeRpc.probeTimeout);
    reader.Fill("platform.registration.rpc_timeout_ms", options.nodeControlRpc.rpcTimeoutMs);
    fillMilliseconds("platform.registration.heartbeat_interval_ms", options.registration.heartbeatInterval);
    fillMilliseconds("platform.nodes.heartbeat_timeout_ms", options.nodes.heartbeatTimeout);
    fillMilliseconds("platform.nodes.sweep_interval_ms", options.nodes.expirySweepInterval);
    options.projection.dbPath = reader.GetOr<std::string>("platform.projection_path", kDefaultRuntimeDbPath);
    options.projection.mode = "platform";
    reader.Fill("platform.dispatch.max_inflight", options.dispatch.executor.maxInflight);
    reader.Fill("platform.dispatch.queue_capacity", options.dispatch.executor.queueCapacity);
    reader.Fill("platform.dispatch.queue_max_payload_bytes", options.dispatch.executor.queueMaxPayloadBytes);
    options.dispatch.maxPayloadBytes = options.maxInputBytes;
    fillMilliseconds("platform.jobs.result_retention_ms", options.jobs.resultRetention);
    fillMilliseconds("platform.jobs.failure_retention_ms", options.jobs.failureRetention);
    fillMilliseconds("platform.jobs.tombstone_retention_ms", options.jobs.tombstoneRetention);
    fillMilliseconds("platform.jobs.sweep_interval_ms", options.dispatch.sweepInterval);
    reader.Fill("platform.jobs.max_admitted_jobs", options.jobs.maxAdmittedJobs);
    reader.Fill("platform.jobs.max_error_message_bytes", options.jobs.maxErrorMessageBytes);
    reader.Fill("platform.jobs.max_diagnostic_bytes", options.jobs.maxDiagnosticBytes);
    reader.Fill("platform.jobs.cleanup_batch_size", options.jobs.cleanupBatchSize);
    auto resultDirectory = options.results.directory.string();
    reader.Fill("platform.results.directory", resultDirectory);
    options.results.directory = resultDirectory;
    reader.Fill("platform.results.max_total_bytes", options.results.maxTotalBytes);
    reader.Fill("platform.results.max_result_bytes", options.results.maxResultBytes);
    reader.Fill("platform.results.min_free_bytes", options.results.minFreeBytes);
    reader.Fill("platform.results.max_downloads", options.results.maxDownloads);
    reader.Fill("platform.http.worker_threads", options.http.workerThreads);
    reader.Fill("platform.http.listen_address", options.http.listenAddress);
    reader.Fill("platform.http.max_queued_requests", options.http.maxQueuedRequests);
    reader.Fill("platform.http.payload_max_bytes", options.http.payloadMaxLength);
    reader.Fill("platform.http.max_buffered_payload_bytes", options.http.maxBufferedPayloadBytes);
    ValidatePlatformOptions(options);
    return options;
}

}  // namespace dcp

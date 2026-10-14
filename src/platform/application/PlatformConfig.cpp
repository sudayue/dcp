#include <array>
#include <chrono>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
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
    if (options.nodeName.empty() || options.nodeName.size() > 128 || options.rpcThreads < 4 ||
        options.rpcThreads > 1024 || options.maxLiveSessions == 0 ||
        options.maxLiveSessions > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        options.maxInputSize == 0 || options.maxInputSize > 256 * 1024 * 1024 || options.payloadDirectory.empty() ||
        options.maxPayloadCacheSize < options.maxInputSize ||
        options.maxPayloadCacheSize > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        throw std::invalid_argument("Platform 名称、线程、会话或输入容量无效");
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
    // 自有字段已经改名，旧键不能被 Fill 静默忽略后退到默认值；数值仍为原毫秒/字节。
    constexpr std::array<std::pair<std::string_view, std::string_view>, 25> kRetiredUnitKeys = {{
        {"platform.max_input_bytes", "platform.max_input_size"},
        {"platform.max_payload_cache_bytes", "platform.max_payload_cache_size"},
        {"platform.max_temporary_data_bytes", "platform.max_payload_cache_size"},
        {"platform.plugin_heartbeat_timeout_ms", "platform.plugin_heartbeat_timeout"},
        {"platform.invocation.timeout_ms", "platform.invocation.timeout"},
        {"platform.shutdown_timeout_ms", "platform.shutdown_timeout"},
        {"platform.node_rpc.connect_timeout_ms", "platform.node_rpc.connect_timeout"},
        {"platform.node_rpc.timeout_ms", "platform.node_rpc.timeout"},
        {"platform.node_rpc.probe_timeout_ms", "platform.node_rpc.probe_timeout"},
        {"platform.registration.rpc_timeout_ms", "platform.registration.rpc_timeout"},
        {"platform.registration.heartbeat_interval_ms", "platform.registration.heartbeat_interval"},
        {"platform.nodes.heartbeat_timeout_ms", "platform.nodes.heartbeat_timeout"},
        {"platform.nodes.sweep_interval_ms", "platform.nodes.sweep_interval"},
        {"platform.dispatch.queue_max_payload_bytes", "platform.dispatch.queue_max_payload_size"},
        {"platform.jobs.result_retention_ms", "platform.jobs.result_retention"},
        {"platform.jobs.failure_retention_ms", "platform.jobs.failure_retention"},
        {"platform.jobs.tombstone_retention_ms", "platform.jobs.tombstone_retention"},
        {"platform.jobs.sweep_interval_ms", "platform.jobs.sweep_interval"},
        {"platform.jobs.max_error_message_bytes", "platform.jobs.max_error_message_size"},
        {"platform.jobs.max_diagnostic_bytes", "platform.jobs.max_diagnostic_size"},
        {"platform.results.max_total_bytes", "platform.results.max_total_size"},
        {"platform.results.max_result_bytes", "platform.results.max_result_size"},
        {"platform.results.min_free_bytes", "platform.results.min_free_size"},
        {"platform.http.payload_max_bytes", "platform.http.payload_max_size"},
        {"platform.http.max_buffered_payload_bytes", "platform.http.max_buffered_payload_size"},
    }};
    for (const auto& [oldKey, newKey] : kRetiredUnitKeys) {
        if (reader.Contains(oldKey)) {
            throw std::invalid_argument(
                "配置字段已改名：" + std::string(oldKey) + "，请使用 " + std::string(newKey) +
                "；数值仍按原毫秒或字节解释"
            );
        }
    }
    if (reader.Contains("platform.temporary_data_directory") || reader.Contains("platform.max_temporary_data_size")) {
        throw std::invalid_argument(
            "旧临时数据配置已移除，请使用 platform.payload_directory 和 platform.max_payload_cache_size"
        );
    }
    if (reader.Contains("platform.plugin_rpc")) {
        throw std::invalid_argument("插件反向探测已移除，请删除 platform.plugin_rpc 配置");
    }
    for (const auto* oldKey : {"platform.http.worker_threads", "platform.http.max_queued_requests"}) {
        if (reader.Contains(oldKey)) {
            throw std::invalid_argument(
                "cpp-httplib 配置已移除：" + std::string(oldKey) +
                "；请使用 platform.http.max_concurrency 控制应用接纳，原线程数或队列长度不能直接换算"
            );
        }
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
    reader.Fill("platform.max_input_size", options.maxInputSize);
    std::string temporaryDirectory = options.payloadDirectory.string();
    reader.Fill("platform.payload_directory", temporaryDirectory);
    options.payloadDirectory = std::move(temporaryDirectory);
    reader.Fill("platform.max_payload_cache_size", options.maxPayloadCacheSize);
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
            TaskDependencyPolicy policy{std::string(entry["plugin_id"].as<std::string>()), {}};
            for (const auto& dependency : entry["dependencies"]) {
                if (!dependency.IsScalar()) {
                    throw std::invalid_argument("Internal 依赖只声明插件 ID，不接受精确发布");
                }
                policy.dependencies.emplace_back(dependency.as<std::string>());
            }
            options.taskDependencies.push_back(std::move(policy));
        }
    }
    const auto fillMilliseconds = [&reader](const std::string& key, std::chrono::milliseconds& duration) {
        auto milliseconds = duration.count();
        reader.Fill(key, milliseconds);
        duration = std::chrono::milliseconds(milliseconds);
    };
    fillMilliseconds("platform.plugin_heartbeat_timeout", options.pluginHeartbeatTimeout);
    fillMilliseconds("platform.invocation.timeout", options.invocationTimeout);
    fillMilliseconds("platform.shutdown_timeout", options.shutdownTimeout);
    reader.Fill("platform.node_rpc.connect_timeout", options.nodeRpc.connectTimeout);
    reader.Fill("platform.node_rpc.timeout", options.nodeRpc.rpcTimeout);
    fillMilliseconds("platform.node_rpc.probe_timeout", options.nodeRpc.probeTimeout);
    reader.Fill("platform.registration.rpc_timeout", options.nodeControlRpc.rpcTimeout);
    fillMilliseconds("platform.registration.heartbeat_interval", options.registration.heartbeatInterval);
    fillMilliseconds("platform.nodes.heartbeat_timeout", options.nodes.heartbeatTimeout);
    fillMilliseconds("platform.nodes.sweep_interval", options.nodes.expirySweepInterval);
    options.projection.dbPath = reader.GetOr<std::string>("platform.projection_path", kDefaultRuntimeDbPath);
    options.projection.mode = "platform";
    reader.Fill("platform.dispatch.max_inflight", options.dispatch.executor.maxInflight);
    reader.Fill("platform.dispatch.queue_capacity", options.dispatch.executor.queueCapacity);
    reader.Fill("platform.dispatch.queue_max_payload_size", options.dispatch.executor.queueMaxPayloadSize);
    options.dispatch.maxPayloadSize = options.maxInputSize;
    fillMilliseconds("platform.jobs.result_retention", options.jobs.resultRetention);
    fillMilliseconds("platform.jobs.failure_retention", options.jobs.failureRetention);
    fillMilliseconds("platform.jobs.tombstone_retention", options.jobs.tombstoneRetention);
    fillMilliseconds("platform.jobs.sweep_interval", options.dispatch.sweepInterval);
    reader.Fill("platform.jobs.max_admitted_jobs", options.jobs.maxAdmittedJobs);
    reader.Fill("platform.jobs.max_error_message_size", options.jobs.maxErrorMessageSize);
    reader.Fill("platform.jobs.max_diagnostic_size", options.jobs.maxDiagnosticSize);
    reader.Fill("platform.jobs.cleanup_batch_size", options.jobs.cleanupBatchSize);
    auto resultDirectory = options.results.directory.string();
    reader.Fill("platform.results.directory", resultDirectory);
    options.results.directory = resultDirectory;
    reader.Fill("platform.results.max_total_size", options.results.maxTotalSize);
    reader.Fill("platform.results.max_result_size", options.results.maxFileSize);
    reader.Fill("platform.results.min_free_size", options.results.minFreeSize);
    reader.Fill("platform.results.max_downloads", options.results.maxReaders);
    reader.Fill("platform.http.max_concurrency", options.http.maxConcurrency);
    reader.Fill("platform.http.listen_address", options.http.listenAddress);
    reader.Fill("platform.http.payload_max_size", options.http.payloadMaxLength);
    reader.Fill("platform.http.max_buffered_payload_size", options.http.maxBufferedPayloadSize);
    if (reader.Contains("platform.http.receive_timeout")) {
        if (!reader.Has("platform.http.receive_timeout")) {
            throw std::invalid_argument("platform.http.receive_timeout 必须为有效的正 int 毫秒数，不能为 null");
        }
        options.http.receiveTimeout =
            std::chrono::milliseconds(reader.Get<std::chrono::milliseconds::rep>("platform.http.receive_timeout"));
        if (!HasControl(options.role)) {
            ValidateReceiveTimeout(options.http.receiveTimeout);
        }
    }
    fillMilliseconds("platform.http.idle_timeout", options.http.idleTimeout);
    fillMilliseconds("platform.http.download_timeout", options.http.downloadTimeout);
    ValidatePlatformOptions(options);
    return options;
}

}  // namespace dcp

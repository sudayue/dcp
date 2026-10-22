#include <chrono>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

#include "PlatformOptions.h"
#include "infra/config/YamlReader.h"
#include "infra/memory/MemoryBudget.h"
#include "infra/net/Endpoint.h"

namespace dcp {
namespace {
void ValidateReceiveTimeout(std::chrono::milliseconds receiveTimeout)
{
    if (receiveTimeout.count() <= 0 || receiveTimeout.count() > std::numeric_limits<int>::max()) {
        throw std::invalid_argument("http.receiveTimeout 必须为 1 至 INT_MAX 毫秒");
    }
}
}  // namespace

void ValidatePlatformOptions(const PlatformOptions& options)
{
    if (options.shutdownTimeout.count() <= 0) {
        throw std::invalid_argument("shutdownTimeout 必须为正毫秒数");
    }
    if (options.taskLimits.maxRootTrees == 0) {
        throw std::invalid_argument("taskLimits.maxRootTrees 必须大于零");
    }
    if (options.taskLimits.maxTaskRecords == 0) {
        throw std::invalid_argument("taskLimits.maxTaskRecords 必须大于零");
    }
    if (options.maxActiveExecutions == 0) {
        throw std::invalid_argument("maxActiveExecutions 必须大于零");
    }
    if (!HasControl(options.role) && !HasExecution(options.role)) {
        throw std::invalid_argument("Platform 角色无效");
    }
    const auto endpoint = net::RequireFixed("Platform RPC endpoint", options.rpcEndpoint);
    constexpr auto kMaxInt = std::numeric_limits<int>::max();
    constexpr auto kMaxIntSize = static_cast<std::size_t>(kMaxInt);
    constexpr std::size_t kMaxInputBytes = 256 * 1024 * 1024;
    if (options.logFile.empty()) {
        throw std::invalid_argument("logFile 不能为空");
    }
    if (options.rpcThreads < 4 || options.rpcThreads > 1024) {
        throw std::invalid_argument("rpcThreads 必须在 4 至 1024 之间");
    }
    if (options.maxLiveSessions == 0 || options.maxLiveSessions > kMaxIntSize) {
        throw std::invalid_argument("maxLiveSessions 必须在 1 至 INT_MAX 之间");
    }
    if (options.maxInputSize == 0 || options.maxInputSize > kMaxInputBytes) {
        throw std::invalid_argument("maxInputSize 必须在 1 字节至 256 MiB 之间");
    }
    if (options.payloadDirectory.empty()) {
        throw std::invalid_argument("payloadDirectory 不能为空");
    }
    if (options.maxPayloadCacheSize < options.maxInputSize || options.maxPayloadCacheSize > kMaxIntSize) {
        throw std::invalid_argument("maxPayloadCacheSize 必须不小于 maxInputSize，且不超过 INT_MAX 字节");
    }
    if (HasControl(options.role) && (options.httpPort <= 0 || options.httpPort > 65535)) {
        throw std::invalid_argument("Platform HTTP 端口无效");
    }
    if (options.projection.dbPath.empty()) {
        throw std::invalid_argument("projection.dbPath 不能为空");
    }
    if (HasControl(options.role)) {
        const auto& channel = options.nodeRpc;
        if (channel.connectTimeout <= 0) {
            throw std::invalid_argument("nodeRpc.connectTimeout 必须为正 int 毫秒数");
        }
        if (channel.rpcTimeout <= 0) {
            throw std::invalid_argument("nodeRpc.rpcTimeout 必须为正 int 毫秒数");
        }
        if (channel.probeTimeout.count() <= 0 || channel.probeTimeout.count() > kMaxInt) {
            throw std::invalid_argument("nodeRpc.probeTimeout 必须为 1 至 INT_MAX 毫秒");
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
        if (jobs.resultRetention.count() <= 0 || jobs.resultRetention > maxRetention) {
            throw std::invalid_argument("jobs.resultRetention 必须为正数且不超过 365 天");
        }
        if (jobs.failureRetention.count() <= 0 || jobs.failureRetention > maxRetention) {
            throw std::invalid_argument("jobs.failureRetention 必须为正数且不超过 365 天");
        }
        if (jobs.tombstoneRetention.count() <= 0 || jobs.tombstoneRetention > maxRetention) {
            throw std::invalid_argument("jobs.tombstoneRetention 必须为正数且不超过 365 天");
        }
        if (options.invocationTimeout.count() <= 0 || options.invocationTimeout.count() > kMaxInt) {
            throw std::invalid_argument("invocationTimeout 必须为 1 至 INT_MAX 毫秒");
        }
        if (jobs.maxAdmittedJobs == 0) {
            throw std::invalid_argument("jobs.maxAdmittedJobs 必须大于零");
        }
        if (jobs.maxErrorMessageSize == 0) {
            throw std::invalid_argument("jobs.maxErrorMessageSize 必须大于零，单位字节");
        }
        if (jobs.maxDiagnosticSize == 0) {
            throw std::invalid_argument("jobs.maxDiagnosticSize 必须大于零，单位字节");
        }
        if (jobs.cleanupBatchSize == 0) {
            throw std::invalid_argument("jobs.cleanupBatchSize 必须大于零");
        }

        if (results.directory.empty()) {
            throw std::invalid_argument("results.directory 不能为空");
        }
        if (results.maxTotalSize == 0) {
            throw std::invalid_argument("results.maxTotalSize 必须大于零，单位字节");
        }
        if (results.maxFileSize == 0 || results.maxFileSize > results.maxTotalSize ||
            results.maxFileSize > kMaxIntSize) {
            throw std::invalid_argument("results.maxFileSize 必须为正，且不超过 results.maxTotalSize 或 INT_MAX 字节");
        }
        if (results.maxReaders == 0) {
            throw std::invalid_argument("results.maxReaders 必须大于零");
        }

        if (dispatch.sweepInterval.count() <= 0) {
            throw std::invalid_argument("dispatch.sweepInterval 必须为正毫秒数");
        }
        if (executor.queueCapacity == 0) {
            throw std::invalid_argument("dispatch.executor.queueCapacity 必须大于零");
        }
        if (executor.queueMaxPayloadSize < dispatch.maxPayloadSize) {
            throw std::invalid_argument("dispatch.executor.queueMaxPayloadSize 必须不小于 dispatch.maxPayloadSize");
        }
        if (dispatch.maxPayloadSize == 0 || dispatch.maxPayloadSize > http.payloadMaxLength) {
            throw std::invalid_argument("dispatch.maxPayloadSize 必须为正，且不超过 http.payloadMaxLength 字节");
        }

        if (http.maxConcurrency == 0 || http.maxConcurrency > kMaxIntSize) {
            throw std::invalid_argument("http.maxConcurrency 必须在 1 至 INT_MAX 之间");
        }
        if (http.listenAddress.empty()) {
            throw std::invalid_argument("http.listenAddress 不能为空");
        }
        if (http.payloadMaxLength == 0 || http.payloadMaxLength > kMaxHttpInputBytes) {
            throw std::invalid_argument("http.payloadMaxLength 必须在 1 字节至 4 MiB 之间");
        }
        if (http.maxBufferedPayloadSize < http.payloadMaxLength || http.maxBufferedPayloadSize > kMaxIntSize) {
            throw std::invalid_argument(
                "http.maxBufferedPayloadSize 必须不小于 http.payloadMaxLength，且不超过 INT_MAX 字节"
            );
        }
        if (http.idleTimeout.count() <= 0 || http.idleTimeout.count() > std::numeric_limits<int>::max() ||
            http.idleTimeout.count() % 1000 != 0) {
            throw std::invalid_argument("http.idleTimeout 必须为 1 至 INT_MAX 毫秒，且为整数秒");
        }
        if (http.downloadTimeout.count() <= 0 || http.downloadTimeout.count() > std::numeric_limits<int>::max()) {
            throw std::invalid_argument("http.downloadTimeout 必须为 1 至 INT_MAX 毫秒");
        }
    }
    if (options.role == PlatformRole::kExecution) {
        net::RequireFixed("Platform control endpoint", options.controlEndpoint);
        if (options.controlEndpoint == options.rpcEndpoint) {
            throw std::invalid_argument("execution 节点的控制地址不能指向自身");
        }
    }
    if (options.projection.dbPath.empty()) {
        throw std::invalid_argument("projection.dbPath 不能为空");
    }
    if (HasControl(options.role)) {
        if (options.nodes.heartbeatTimeout.count() <= 0) {
            throw std::invalid_argument("nodes.heartbeatTimeout 必须为正毫秒数");
        }
        if (options.nodes.expirySweepInterval.count() <= 0 || options.nodes.expirySweepInterval.count() > kMaxInt) {
            throw std::invalid_argument("nodes.expirySweepInterval 必须为 1 至 INT_MAX 毫秒");
        }
    }
    if (options.role == PlatformRole::kCombined &&
        options.nodes.heartbeatTimeout <= options.registration.heartbeatInterval) {
        throw std::invalid_argument("本机节点租约须长于实际登记心跳间隔");
    }
    if (options.role == PlatformRole::kExecution) {
        ValidateNodeControlClientOptions(options.nodeControlRpc);
    }
    if (HasExecution(options.role)) {
        if (options.registration.heartbeatInterval.count() <= 0) {
            throw std::invalid_argument("registration.heartbeatInterval 必须为正毫秒数");
        }
        if (options.nodeRpc.rpcTimeout <= 0) {
            throw std::invalid_argument("nodeRpc.rpcTimeout 必须为正 int 毫秒数");
        }
        if (options.pluginHeartbeatTimeout.count() <= 0) {
            throw std::invalid_argument("pluginHeartbeatTimeout 必须为正毫秒数");
        }
    }
    const auto resultReserve = HasControl(options.role) ? options.results.maxFileSize : 0;
    const auto inputReserve = HasControl(options.role) ? options.http.payloadMaxLength : options.maxInputSize;
    if (options.managedMemoryBytes == 0 || options.memoryMaxBytes <= options.managedMemoryBytes ||
        resultReserve >= options.managedMemoryBytes || inputReserve >= options.managedMemoryBytes - resultReserve ||
        kPlatformTransferReserveBytes >= options.managedMemoryBytes - resultReserve - inputReserve) {
        throw std::invalid_argument(
            "Platform 必须显式配置 0 < managed_memory_bytes < memory_max_bytes，并容纳输入与发送保底"
        );
    }
    const auto protectedBytes = resultReserve + kPlatformTransferReserveBytes + (HasControl(options.role) ? 1 : 0);
    if (options.memoryBudget && (options.memoryBudget->Limit() != options.managedMemoryBytes ||
                                 options.memoryBudget->Snapshot().protectedBytes < protectedBytes)) {
        throw std::invalid_argument("注入的 Platform 进程预算或发送保护区与配置不一致");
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
    options.memoryMaxBytes = reader.Get<std::size_t>("platform.resources.memory_max_bytes");
    options.managedMemoryBytes = reader.Get<std::size_t>("platform.resources.managed_memory_bytes");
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
    auto projectionPath = options.projection.dbPath.string();
    reader.Fill("platform.projection_path", projectionPath);
    options.projection.dbPath = std::move(projectionPath);
    auto resultDirectory = options.results.directory.string();
    reader.Fill("platform.results.directory", resultDirectory);
    options.results.directory = std::move(resultDirectory);
    reader.Fill("platform.http.listen_address", options.http.listenAddress);
    return options;
}

}  // namespace dcp

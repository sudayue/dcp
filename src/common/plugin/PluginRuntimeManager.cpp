/**
 * @file PluginRuntimeManager.cpp
 * @brief brpc 插件进程管理器实现
 *
 * LoadFromDirectory：发现 manifest、按算法去重、逐插件 StartRuntimeLocked（Launch + Handshake）。
 * Execute：EnsureRuntimeHealthy 后 RPC；失败则 RestartRuntime 并重试一次 Invoke。
 */

#include "PluginRuntimeManager.h"

#include <signal.h>

#include <algorithm>
#include <chrono>
#include <thread>

#include <brpc/controller.h>

#include "PluginProcessLauncher.h"
#include "utils/log.h"

namespace dcp {
namespace {

// 与 plugin.yaml protocol_version 及插件侧 Handshake 常量保持一致。
constexpr int kPluginProtocolVersion = 1;
constexpr int kPluginHandshakeTimeoutMs = 3000;
constexpr int kPluginTransportErrorCode = 7001;
constexpr int kPluginConnectTimeoutMs = 500;
constexpr int kPluginRpcTimeoutMs = 1000;
constexpr int kPluginRestartWaitMs = 100;

bool IsProcessAlive(pid_t pid) {
    if (pid <= 0) {
        return false;
    }
    return kill(pid, 0) == 0;
}

std::vector<std::string> NormalizeAlgorithms(const std::vector<std::string>& algorithms) {
    std::vector<std::string> normalized;
    normalized.reserve(algorithms.size());
    for (const auto& algorithm : algorithms) {
        if (!algorithm.empty()) {
            normalized.push_back(algorithm);
        }
    }
    std::sort(normalized.begin(), normalized.end());
    normalized.erase(std::unique(normalized.begin(), normalized.end()), normalized.end());
    return normalized;
}

}  // namespace

PluginRuntimeManager::PluginRuntimeManager() = default;

PluginRuntimeManager::~PluginRuntimeManager() {
    StopAll();
}

bool PluginRuntimeManager::LoadFromDirectory(const std::string& pluginRootDir) {
    StopAll();

    std::vector<std::string> errors;
    auto manifests = DiscoverPluginManifests(pluginRootDir, &errors);
    for (const auto& error : errors) {
        WARNLOG("Plugin manifest skipped: %s", error.c_str());
    }
    if (manifests.empty()) {
        ERRLOG("No plugin manifests loaded from: %s", pluginRootDir.c_str());
        return false;
    }

    std::vector<std::shared_ptr<RuntimeState>> runtimes;
    std::unordered_map<std::string, std::shared_ptr<RuntimeState>> algorithmIndex;
    for (const auto& manifest : manifests) {
        auto runtime = std::make_shared<RuntimeState>();
        runtime->manifest = manifest;
        {
            std::unique_lock<std::mutex> lock(runtime->mutex);
            if (!StartRuntimeLocked(runtime.get())) {
                WARNLOG("Failed to start plugin runtime: plugin=%s", manifest.pluginId.c_str());
                continue;
            }
        }

        // 全局算法名唯一：与已有索引冲突则放弃该插件并停止已拉起的进程。
        bool duplicated = false;
        for (const auto& algorithm : runtime->manifest.algorithms) {
            if (algorithmIndex.count(algorithm) > 0) {
                duplicated = true;
                WARNLOG("Duplicate algorithm '%s', skipping plugin %s",
                        algorithm.c_str(), runtime->manifest.pluginId.c_str());
                break;
            }
        }
        if (duplicated) {
            std::unique_lock<std::mutex> lock(runtime->mutex);
            StopRuntimeLocked(runtime.get());
            continue;
        }

        runtimes.push_back(runtime);
        for (const auto& algorithm : runtime->manifest.algorithms) {
            algorithmIndex[algorithm] = runtime;
        }
        INFOLOG("Plugin runtime ready: plugin=%s", runtime->manifest.pluginId.c_str());
    }

    std::lock_guard<std::mutex> lock(m_managerMutex);
    m_stopping = false;
    m_runtimes = std::move(runtimes);
    m_algorithmIndex = std::move(algorithmIndex);
    return !m_algorithmIndex.empty();
}

void PluginRuntimeManager::StopAll() {
    std::vector<std::shared_ptr<RuntimeState>> runtimes;
    {
        std::lock_guard<std::mutex> lock(m_managerMutex);
        m_stopping = true;
        runtimes = m_runtimes;
        m_runtimes.clear();
        m_algorithmIndex.clear();
    }

    for (auto& runtime : runtimes) {
        std::unique_lock<std::mutex> lock(runtime->mutex);
        runtime->stopping = true;
        while (runtime->restarting) {
            runtime->cv.wait(lock);
        }
        StopRuntimeLocked(runtime.get());
        runtime->stopping = false;
    }
}

bool PluginRuntimeManager::HasAlgorithm(const std::string& algorithm) const {
    std::lock_guard<std::mutex> lock(m_managerMutex);
    return m_algorithmIndex.count(algorithm) > 0;
}

std::vector<std::string> PluginRuntimeManager::ListAlgorithms() const {
    std::lock_guard<std::mutex> lock(m_managerMutex);
    std::vector<std::string> algorithms;
    algorithms.reserve(m_algorithmIndex.size());
    for (const auto& [algorithm, _] : m_algorithmIndex) {
        algorithms.push_back(algorithm);
    }
    return algorithms;
}

bool PluginRuntimeManager::Execute(const std::string& algorithm,
                                   const std::string& requestId,
                                   const std::string& payloadJson,
                                   const std::string& outputDir,
                                   PluginExecutionResult* result) {
    if (result == nullptr) {
        return false;
    }

    std::shared_ptr<RuntimeState> runtime;
    {
        std::lock_guard<std::mutex> lock(m_managerMutex);
        auto it = m_algorithmIndex.find(algorithm);
        if (it == m_algorithmIndex.end()) {
            result->code = 404;
            result->message = "unknown algorithm: " + algorithm;
            return false;
        }
        runtime = it->second;
    }

    if (!EnsureRuntimeHealthy(runtime.get())) {
        result->code = kPluginTransportErrorCode;
        result->message = "plugin runtime unavailable";
        return false;
    }

    auto invoke = [&](const std::shared_ptr<RuntimeClient>& client) -> bool {
        dcp::plugin::v1::PluginExecuteRequest request;
        request.set_request_id(requestId);
        request.set_algorithm(algorithm);
        request.set_payload_json(payloadJson);
        request.set_timeout_ms(runtime->manifest.defaultTimeoutMs);
        request.set_output_dir(outputDir);

        dcp::plugin::v1::PluginExecuteResponse response;
        brpc::Controller cntl;
        cntl.set_timeout_ms(runtime->manifest.defaultTimeoutMs);
        client->stub->Execute(&cntl, &request, &response, nullptr);
        if (cntl.Failed()) {
            result->code = kPluginTransportErrorCode;
            result->message = cntl.ErrorText();
            return false;
        }

        result->code = response.code();
        result->message = response.message();
        result->resultType = response.result_type();
        result->resultData = response.result_data();
        result->resultPath = response.result_path();
        result->resultFilename = response.result_filename();
        return true;
    };

    std::shared_ptr<RuntimeClient> client;
    {
        std::lock_guard<std::mutex> lock(runtime->mutex);
        client = runtime->client;
    }
    if (client == nullptr) {
        result->code = kPluginTransportErrorCode;
        result->message = "plugin runtime unavailable";
        return false;
    }

    if (invoke(client)) {
        return true;
    }

    // 传输或 stub 失败：尝试重启子进程后重试一次 Execute。
    WARNLOG("Plugin Execute failed: plugin=%s, err=%s",
            runtime->manifest.pluginId.c_str(), result->message.c_str());
    if (!RestartRuntime(runtime.get())) {
        result->code = kPluginTransportErrorCode;
        if (result->message.empty()) {
            result->message = "plugin runtime unavailable";
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(runtime->mutex);
        client = runtime->client;
    }
    if (client == nullptr) {
        result->code = kPluginTransportErrorCode;
        result->message = "plugin runtime unavailable";
        return false;
    }
    if (!invoke(client)) {
        WARNLOG("Plugin Execute failed after restart: plugin=%s, err=%s",
                runtime->manifest.pluginId.c_str(), result->message.c_str());
        result->code = kPluginTransportErrorCode;
        return false;
    }
    return true;
}

std::shared_ptr<PluginRuntimeManager::RuntimeClient>
PluginRuntimeManager::BuildClient(const std::string& endpoint) const {
    auto client = std::make_shared<RuntimeClient>();
    client->endpoint = endpoint;

    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.connect_timeout_ms = kPluginConnectTimeoutMs;
    options.timeout_ms = kPluginRpcTimeoutMs;
    options.max_retry = 0;
    if (client->channel.Init(endpoint.c_str(), &options) != 0) {
        WARNLOG("Failed to init plugin channel: endpoint=%s", endpoint.c_str());
        return nullptr;
    }
    client->stub = std::make_unique<dcp::plugin::v1::PluginRuntimeService_Stub>(&client->channel);
    return client;
}

bool PluginRuntimeManager::StartRuntimeLocked(RuntimeState* runtime) {
    PluginProcessLauncher::LaunchResult launchResult;
    std::string error;
    if (!PluginProcessLauncher::Launch(runtime->manifest.entryPath,
                                       kPluginHandshakeTimeoutMs,
                                       &launchResult,
                                       &error)) {
        ERRLOG("Failed to launch plugin=%s: %s",
               runtime->manifest.pluginId.c_str(), error.c_str());
        return false;
    }

    auto client = BuildClient(launchResult.endpoint);
    if (client == nullptr) {
        PluginProcessLauncher::Terminate(launchResult.pid);
        return false;
    }

    runtime->pid = launchResult.pid;
    runtime->client = client;
    if (!Handshake(runtime, client)) {
        StopRuntimeLocked(runtime);
        return false;
    }
    ++runtime->generation;
    return true;
}

bool PluginRuntimeManager::Handshake(RuntimeState* runtime,
                                     const std::shared_ptr<RuntimeClient>& client) const {
    // 插件可能稍晚就绪：在窗口内轮询 Handshake，校验 id/version/protocol 及 algorithms 集合。
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kPluginHandshakeTimeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        dcp::plugin::v1::PluginHandshakeRequest request;
        request.set_protocol_version(kPluginProtocolVersion);
        dcp::plugin::v1::PluginHandshakeResponse response;
        brpc::Controller cntl;
        cntl.set_timeout_ms(kPluginConnectTimeoutMs);
        client->stub->Handshake(&cntl, &request, &response, nullptr);
        if (!cntl.Failed() && response.code() == 0) {
            if (response.protocol_version() != runtime->manifest.protocolVersion ||
                response.plugin_id() != runtime->manifest.pluginId ||
                response.plugin_version() != runtime->manifest.pluginVersion) {
                WARNLOG("Plugin handshake mismatch: plugin=%s", runtime->manifest.pluginId.c_str());
                return false;
            }
            if (!ValidateHandshakeAlgorithms(runtime, response)) {
                WARNLOG("Plugin handshake algorithms mismatch: plugin=%s",
                        runtime->manifest.pluginId.c_str());
                return false;
            }
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    WARNLOG("Plugin handshake timed out: plugin=%s", runtime->manifest.pluginId.c_str());
    return false;
}

bool PluginRuntimeManager::EnsureRuntimeHealthy(RuntimeState* runtime) {
    std::unique_lock<std::mutex> lock(runtime->mutex);
    while (runtime->restarting) {
        runtime->cv.wait(lock);
    }
    if (runtime->stopping) {
        return false;
    }
    if (runtime->client != nullptr && IsProcessAlive(runtime->pid)) {
        return true;
    }
    lock.unlock();
    return RestartRuntime(runtime);
}

bool PluginRuntimeManager::RestartRuntime(RuntimeState* runtime) {
    std::unique_lock<std::mutex> lock(runtime->mutex);
    while (runtime->restarting) {
        runtime->cv.wait(lock);
    }
    if (runtime->stopping) {
        return false;
    }
    if (runtime->client != nullptr && IsProcessAlive(runtime->pid)) {
        return true;
    }

    runtime->restarting = true;
    StopRuntimeLocked(runtime);
    std::this_thread::sleep_for(std::chrono::milliseconds(kPluginRestartWaitMs));
    const bool ok = StartRuntimeLocked(runtime);
    runtime->restarting = false;
    runtime->cv.notify_all();
    return ok;
}

void PluginRuntimeManager::StopRuntimeLocked(RuntimeState* runtime) {
    runtime->client.reset();
    if (runtime->pid <= 0) {
        return;
    }
    PluginProcessLauncher::Terminate(runtime->pid);
    runtime->pid = -1;
}

bool PluginRuntimeManager::ValidateHandshakeAlgorithms(
    const RuntimeState* runtime,
    const dcp::plugin::v1::PluginHandshakeResponse& response) const {
    std::vector<std::string> responseAlgorithms;
    responseAlgorithms.reserve(response.algorithms_size());
    for (const auto& algorithm : response.algorithms()) {
        responseAlgorithms.push_back(algorithm);
    }

    const auto manifestAlgorithms = NormalizeAlgorithms(runtime->manifest.algorithms);
    const auto handshakeAlgorithms = NormalizeAlgorithms(responseAlgorithms);
    return manifestAlgorithms == handshakeAlgorithms;
}

}  // namespace dcp

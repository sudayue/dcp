/**
 * @file PluginRuntimeManager.cpp
 * @brief brpc 插件进程管理器实现
 *
 * LoadFromDirectory：发现 manifest、按算法去重、逐插件 StartRuntimeLocked（Launch + Handshake）。
 * Execute：EnsureRuntimeHealthy 后 RPC；失败则 RestartRuntime 并重试一次 Invoke。
 */

#include "PluginRuntimeManager.h"

#include <algorithm>
#include <chrono>
#include <thread>

#include <brpc/controller.h>

#include "PluginConstants.h"
#include "PluginProcessLauncher.h"
#include "utils/log.h"

namespace dcp {
namespace {

// 超时与等待常量（协议版本与错误码见 PluginConstants.h）
constexpr int kPluginHandshakeTimeoutMs = 3000;
constexpr int kPluginConnectTimeoutMs = 500;
constexpr int kPluginRpcTimeoutMs = 1000;
constexpr int kPluginRestartWaitMs = 100;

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
    // 同步构建缓存列表，避免 ListAlgorithms 每次遍历 map
    m_cachedAlgorithmList.clear();
    m_cachedAlgorithmList.reserve(m_algorithmIndex.size());
    for (const auto& [algorithmName, algorithmState] : m_algorithmIndex) {
        m_cachedAlgorithmList.push_back(algorithmName);
    }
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
        m_cachedAlgorithmList.clear();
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
    return m_cachedAlgorithmList;
}

bool PluginRuntimeManager::Execute(const google::protobuf::Message* request,
                                   google::protobuf::Message* response) {
    if (!request || !response) {
        return false;
    }

    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    // 运行时类型校验（生产环境不依赖 assert）
    if (request->GetDescriptor() != dcp::plugin::v1::PluginExecuteRequest::descriptor() ||
        response->GetDescriptor() != dcp::plugin::v1::PluginExecuteResponse::descriptor()) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("internal type mismatch");
        return false;
    }

    const std::string& algorithm = pluginReq->algorithm();

    std::shared_ptr<RuntimeState> runtime;
    {
        std::lock_guard<std::mutex> lock(m_managerMutex);
        auto it = m_algorithmIndex.find(algorithm);
        if (it == m_algorithmIndex.end()) {
            pluginResp->set_code(kPluginErrorUnknownAlgorithm);
            pluginResp->set_message("unknown algorithm: " + algorithm);
            return false;
        }
        runtime = it->second;
    }

    if (!EnsureRuntimeHealthy(runtime.get())) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("plugin runtime unavailable");
        return false;
    }

    auto invoke = [&](const std::shared_ptr<RuntimeClient>& client) -> bool {
        brpc::Controller cntl;
        cntl.set_timeout_ms(runtime->manifest.defaultTimeoutMs);
        client->stub->Execute(&cntl, pluginReq, pluginResp, nullptr);
        if (cntl.Failed()) {
            pluginResp->set_code(kPluginErrorTransportError);
            pluginResp->set_message(cntl.ErrorText());
            return false;
        }
        return true;
    };

    std::shared_ptr<RuntimeClient> client;
    {
        std::lock_guard<std::mutex> lock(runtime->mutex);
        client = runtime->client;
    }
    if (client == nullptr) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("plugin runtime unavailable");
        return false;
    }

    if (invoke(client)) {
        return true;
    }

    // 传输或 stub 失败：尝试重启子进程后重试一次 Execute。
    WARNLOG("Plugin Execute failed: plugin=%s, err=%s",
            runtime->manifest.pluginId.c_str(), pluginResp->message().c_str());
    if (!RestartRuntime(runtime.get())) {
        pluginResp->set_code(kPluginErrorTransportError);
        if (pluginResp->message().empty()) {
            pluginResp->set_message("plugin runtime unavailable");
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(runtime->mutex);
        client = runtime->client;
    }
    if (client == nullptr) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("plugin runtime unavailable");
        return false;
    }
    if (!invoke(client)) {
        WARNLOG("Plugin Execute failed after restart: plugin=%s, err=%s",
                runtime->manifest.pluginId.c_str(), pluginResp->message().c_str());
        pluginResp->set_code(kPluginErrorTransportError);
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
                                       runtime->manifest.packageDir,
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
    if (runtime->client != nullptr && PluginProcessLauncher::IsAlive(runtime->pid)) {
        return true;
    }
    lock.unlock();
    return RestartRuntime(runtime);
}

bool PluginRuntimeManager::RestartRuntime(RuntimeState* runtime) {
    // 标记 restarting 并停止旧进程（需持锁完成状态变更）
    {
        std::unique_lock<std::mutex> lock(runtime->mutex);
        while (runtime->restarting) {
            runtime->cv.wait(lock);
        }
        if (runtime->stopping) {
            return false;
        }
        if (runtime->client != nullptr && PluginProcessLauncher::IsAlive(runtime->pid)) {
            return true;
        }

        runtime->restarting = true;
        StopRuntimeLocked(runtime);
    }
    // 释放锁后执行耗时 I/O（Launch + Handshake），避免长时间阻塞其他线程

    std::this_thread::sleep_for(std::chrono::milliseconds(kPluginRestartWaitMs));

    // 启动新进程（I/O 密集，不加锁）
    PluginProcessLauncher::LaunchResult launchResult;
    std::string error;
    if (!PluginProcessLauncher::Launch(runtime->manifest.entryPath,
                                       runtime->manifest.packageDir,
                                       kPluginHandshakeTimeoutMs,
                                       &launchResult,
                                       &error)) {
        ERRLOG("Failed to relaunch plugin=%s: %s",
               runtime->manifest.pluginId.c_str(), error.c_str());
        std::unique_lock<std::mutex> lock(runtime->mutex);
        runtime->restarting = false;
        runtime->cv.notify_all();
        return false;
    }

    auto client = BuildClient(launchResult.endpoint);
    if (client == nullptr) {
        PluginProcessLauncher::Terminate(launchResult.pid);
        std::unique_lock<std::mutex> lock(runtime->mutex);
        runtime->restarting = false;
        runtime->cv.notify_all();
        return false;
    }

    // 重新持锁，更新 runtime 状态
    {
        std::unique_lock<std::mutex> lock(runtime->mutex);
        runtime->pid = launchResult.pid;
        runtime->client = client;
        if (!Handshake(runtime, client)) {
            StopRuntimeLocked(runtime);
            runtime->restarting = false;
            runtime->cv.notify_all();
            return false;
        }
        ++runtime->generation;
        runtime->restarting = false;
        runtime->cv.notify_all();
    }
    return true;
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

    // manifest.algorithms 已在 LoadPluginManifest 时预规范化，仅对 handshake 响应侧做规范化。
    const auto handshakeAlgorithms = NormalizeAlgorithms(responseAlgorithms);
    return runtime->manifest.algorithms == handshakeAlgorithms;
}

}  // namespace dcp

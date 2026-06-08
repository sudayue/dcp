/**
 * @file PluginRuntimeManager.cpp
 * @brief brpc 插件进程管理器实现
 *
 * LoadFromDirectory：发现 manifest、按算法去重、逐插件 DoLaunchAndHandshake（Launch + Handshake）。
 * Execute：EnsureRuntimeHealthy 后 RPC；失败则 RestartRuntime 并重试一次。
 */

#include "PluginRuntimeManager.h"

#include <algorithm>
#include <chrono>
#include <thread>

#include "compat/MemoryCompat.h"
#include <brpc/controller.h>

#include "plugin/PluginConstants.h"
#include "PluginProcessLauncher.h"
#include "utils/log.h"

namespace dcp {

PluginRuntimeManager::PluginRuntimeManager() = default;

PluginRuntimeManager::~PluginRuntimeManager()
{
    StopAll();
}

void PluginRuntimeManager::SetPluginHostPath(const std::string& path)
{
    m_pluginHostPath = path;
}

bool PluginRuntimeManager::LoadFromDirectory(const std::string& pluginRootDir)
{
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

    // 第一遍：仅在 manifest 之间检测算法重复，避免先启动后杀进程的浪费。
    // 首个声明某算法的 manifest 获胜，后续重复声明该算法的 manifest 被跳过。
    std::unordered_map<std::string, size_t> firstWithAlgorithm;
    std::vector<bool> skip(manifests.size(), false);
    for (size_t i = 0; i < manifests.size(); ++i) {
        for (const auto& algo : manifests[i].algorithms) {
            // C++11: try_emplace 不可用，使用 find + emplace 等效实现
            auto it = firstWithAlgorithm.find(algo);
            bool inserted = false;
            if (it == firstWithAlgorithm.end()) {
                it = firstWithAlgorithm.emplace(algo, i).first;
                inserted = true;
            }
            if (!inserted && it->second != i) {
                skip[i] = true;
                WARNLOG("Duplicate algorithm '%s', skipping plugin %s (already in %s)", algo.c_str(),
                        manifests[i].pluginId.c_str(), manifests[it->second].pluginId.c_str());
                break;  // 找到一个重复算法即跳过该 manifest
            }
        }
    }

    // 第二遍：仅启动非重复的 manifest
    std::vector<std::shared_ptr<RuntimeState>> runtimes;
    std::unordered_map<std::string, std::shared_ptr<RuntimeState>> algorithmIndex;
    for (size_t i = 0; i < manifests.size(); ++i) {
        if (skip[i]) {
            continue;
        }
        auto runtime = StartRuntime(manifests[i]);
        if (!runtime) {
            WARNLOG("Failed to start plugin runtime: plugin=%s", manifests[i].pluginId.c_str());
            continue;
        }

        runtimes.push_back(runtime);
        for (const auto& algorithm : runtime->manifest.algorithms) {
            algorithmIndex[algorithm] = runtime;
        }
        INFOLOG("Plugin runtime ready: plugin=%s", runtime->manifest.pluginId.c_str());
    }

    // 构建 plugin_id 索引
    std::unordered_map<std::string, std::shared_ptr<RuntimeState>> pluginIdIndex;
    for (const auto& rt : runtimes) {
        pluginIdIndex[rt->manifest.pluginId] = rt;
    }

    std::lock_guard<bthread::Mutex> lock(m_managerMutex);
    m_stopping = false;
    m_runtimes = std::move(runtimes);
    m_algorithmIndex = std::move(algorithmIndex);
    m_pluginIdIndex = std::move(pluginIdIndex);
    m_cachedAlgorithmList = BuildAlgorithmList(m_algorithmIndex);
    return !m_algorithmIndex.empty();
}

void PluginRuntimeManager::StopAll()
{
    std::vector<std::shared_ptr<RuntimeState>> runtimes;
    {
        std::lock_guard<bthread::Mutex> lock(m_managerMutex);
        m_stopping = true;
        runtimes = m_runtimes;
        m_runtimes.clear();
        m_algorithmIndex.clear();
        m_pluginIdIndex.clear();
        m_cachedAlgorithmList.clear();
    }

    for (auto& runtime : runtimes) {
        StopRuntimeWithWait(runtime, "StopAll");
    }
}

bool PluginRuntimeManager::HasAlgorithm(const std::string& algorithm) const
{
    std::lock_guard<bthread::Mutex> lock(m_managerMutex);
    return m_algorithmIndex.count(algorithm) > 0;
}

std::vector<std::string> PluginRuntimeManager::ListAlgorithms() const
{
    std::lock_guard<bthread::Mutex> lock(m_managerMutex);
    return m_cachedAlgorithmList;
}

bool PluginRuntimeManager::Execute(const dcp::plugin::v1::PluginExecuteRequest* pluginReq,
                                   dcp::plugin::v1::PluginExecuteResponse* pluginResp)
{
    if (!pluginReq || !pluginResp) {
        ERRLOG("PluginRuntimeManager::Execute: null request or response pointer");
        return false;
    }

    const std::string& algorithm = pluginReq->algorithm();
    const std::string& pluginId = pluginReq->plugin_id();

    // 路由优先级：plugin_id 非空 > algorithm 非空 > 失败
    std::shared_ptr<RuntimeState> runtime;
    {
        std::lock_guard<bthread::Mutex> lock(m_managerMutex);
        if (!pluginId.empty()) {
            auto it = m_pluginIdIndex.find(pluginId);
            if (it != m_pluginIdIndex.end()) {
                runtime = it->second;
            }
        }
        if (!runtime && !algorithm.empty()) {
            auto it = m_algorithmIndex.find(algorithm);
            if (it != m_algorithmIndex.end()) {
                runtime = it->second;
            }
        }
    }

    if (!runtime) {
        pluginResp->set_code(kPluginErrorUnknownAlgorithm);
        pluginResp->set_message("no plugin found: plugin_id=" + pluginId + " algorithm=" + algorithm);
        WARNLOG("PluginRuntimeManager::Execute: no plugin found — plugin_id=%s algorithm=%s",
                pluginId.c_str(), algorithm.c_str());
        return false;
    }

    // 如果 algorithm 为空，自动填充 manifest 中的第一个算法
    if (algorithm.empty() && !runtime->manifest.algorithms.empty()) {
        const_cast<dcp::plugin::v1::PluginExecuteRequest*>(pluginReq)
            ->set_algorithm(runtime->manifest.algorithms[0]);
    }

    INFOLOG("PluginRuntimeManager::Execute: plugin_id=%s algorithm=%s → plugin=%s",
            pluginId.c_str(), pluginReq->algorithm().c_str(),
            runtime->manifest.pluginId.c_str());

    if (!EnsureRuntimeHealthy(runtime.get())) {
        pluginResp->set_code(kPluginErrorTransportError);
        pluginResp->set_message("plugin runtime unavailable");
        return false;
    }

    auto doAttempt = [&]() -> bool {
        std::shared_ptr<RuntimeClient> client;
        {
            std::lock_guard<bthread::Mutex> lock(runtime->mutex);
            client = runtime->client;
        }
        if (client == nullptr) {
            pluginResp->set_code(kPluginErrorTransportError);
            pluginResp->set_message("plugin runtime unavailable");
            return false;
        }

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

    // 首次尝试
    if (doAttempt()) {
        return true;
    }

    // 重启后重试一次
    WARNLOG("Plugin Execute failed: plugin=%s, err=%s", runtime->manifest.pluginId.c_str(),
            pluginResp->message().c_str());
    if (!RestartRuntime(runtime.get())) {
        if (pluginResp->message().empty()) {
            pluginResp->set_code(kPluginErrorTransportError);
            pluginResp->set_message("plugin runtime unavailable");
        }
        return false;
    }
    if (doAttempt()) {
        return true;
    }

    // 两次均失败
    WARNLOG("Plugin Execute failed after retry: plugin=%s, err=%s", runtime->manifest.pluginId.c_str(),
            pluginResp->message().c_str());
    pluginResp->set_code(kPluginErrorTransportError);
    return false;
}

std::shared_ptr<PluginRuntimeManager::RuntimeClient> PluginRuntimeManager::BuildClient(
    const std::string& endpoint) const
{
    auto client = std::make_shared<RuntimeClient>();

    brpc::ChannelOptions options;
    options.protocol = kPluginProtocol;
    options.connect_timeout_ms = kPluginHandshakeRpcTimeoutMs;
    options.timeout_ms = kPluginConnectTimeoutMs;
    options.max_retry = 0;
    if (client->channel.Init(endpoint.c_str(), &options) != 0) {
        WARNLOG("Failed to init plugin channel: endpoint=%s", endpoint.c_str());
        return nullptr;
    }
    client->stub = dcp::make_unique<dcp::plugin::v1::PluginRuntimeService_Stub>(&client->channel);
    return client;
}

bool PluginRuntimeManager::LoadPlugin(const std::string& pluginDir, PluginInfo* info)
{
    PluginManifest manifest;
    std::string error;
    if (!LoadPluginManifest(pluginDir, &manifest, &error)) {
        ERRLOG("LoadPlugin: failed to load manifest from %s: %s", pluginDir.c_str(), error.c_str());
        return false;
    }

    auto runtime = StartRuntime(manifest);
    if (!runtime) {
        ERRLOG("LoadPlugin: failed to start %s", manifest.pluginId.c_str());
        return false;
    }

    {
        std::lock_guard<bthread::Mutex> lock(m_managerMutex);
        std::string conflictError;
        if (HasRuntimeConflictLocked(manifest, &conflictError)) {
            ERRLOG("LoadPlugin: %s", conflictError.c_str());
            StopRuntimeWithWait(runtime, "LoadPlugin");
            return false;
        }
        AddRuntimeLocked(runtime);
    }

    INFOLOG("Plugin loaded at runtime (distributed): plugin=%s algorithms=%zu", manifest.pluginId.c_str(),
            manifest.algorithms.size());

    if (info) {
        *info = BuildPluginInfo(*runtime);
    }
    return true;
}

bool PluginRuntimeManager::UnloadPlugin(const std::string& pluginId)
{
    std::shared_ptr<RuntimeState> target;
    {
        std::lock_guard<bthread::Mutex> lock(m_managerMutex);
        RemoveRuntimeLocked(pluginId, &target);
    }

    if (!target) {
        WARNLOG("UnloadPlugin: plugin_id '%s' not found", pluginId.c_str());
        return false;
    }

    StopRuntimeWithWait(target, "UnloadPlugin");
    INFOLOG("Plugin unloaded at runtime (distributed): plugin=%s", pluginId.c_str());
    return true;
}

std::vector<PluginInfo> PluginRuntimeManager::ListLoadedPlugins() const
{
    std::lock_guard<bthread::Mutex> lock(m_managerMutex);
    std::vector<PluginInfo> result;
    result.reserve(m_runtimes.size());
    for (const auto& runtime : m_runtimes) {
        result.push_back(BuildPluginInfo(*runtime));
    }
    return result;
}

std::shared_ptr<PluginRuntimeManager::RuntimeState> PluginRuntimeManager::StartRuntime(const PluginManifest& manifest)
{
    auto runtime = std::make_shared<RuntimeState>();
    runtime->manifest = manifest;
    std::unique_lock<bthread::Mutex> lock(runtime->mutex);
    if (!DoLaunchAndHandshake(runtime.get())) {
        return nullptr;
    }
    return runtime;
}

bool PluginRuntimeManager::HasRuntimeConflictLocked(const PluginManifest& manifest, std::string* error) const
{
    for (const auto& existing : m_runtimes) {
        if (existing->manifest.pluginId == manifest.pluginId) {
            if (error != nullptr) {
                *error = "plugin_id '" + manifest.pluginId + "' already loaded";
            }
            return true;
        }
    }

    for (const auto& algorithm : manifest.algorithms) {
        auto it = m_algorithmIndex.find(algorithm);
        if (it != m_algorithmIndex.end()) {
            if (error != nullptr) {
                *error = "algorithm '" + algorithm + "' conflicts with plugin '" + it->second->manifest.pluginId + "'";
            }
            return true;
        }
    }
    return false;
}

void PluginRuntimeManager::AddRuntimeLocked(const std::shared_ptr<RuntimeState>& runtime)
{
    m_runtimes.push_back(runtime);
    m_pluginIdIndex[runtime->manifest.pluginId] = runtime;
    for (const auto& algorithm : runtime->manifest.algorithms) {
        m_algorithmIndex[algorithm] = runtime;
    }
    m_cachedAlgorithmList = BuildAlgorithmList(m_algorithmIndex);
}

bool PluginRuntimeManager::RemoveRuntimeLocked(const std::string& pluginId, std::shared_ptr<RuntimeState>* runtime)
{
    for (auto it = m_runtimes.begin(); it != m_runtimes.end(); ++it) {
        if ((*it)->manifest.pluginId != pluginId) {
            continue;
        }
        if (runtime != nullptr) {
            *runtime = *it;
        }
        m_pluginIdIndex.erase((*it)->manifest.pluginId);
        for (const auto& algorithm : (*it)->manifest.algorithms) {
            m_algorithmIndex.erase(algorithm);
        }
        m_runtimes.erase(it);
        m_cachedAlgorithmList = BuildAlgorithmList(m_algorithmIndex);
        return true;
    }
    return false;
}

void PluginRuntimeManager::StopRuntimeWithWait(const std::shared_ptr<RuntimeState>& runtime, const char* context)
{
    std::unique_lock<bthread::Mutex> lock(runtime->mutex);
    runtime->stopping = true;
    while (runtime->restarting) {
        if (runtime->cv.wait_for(lock, kPluginThreadCoordTimeoutMs * 1000L) == ETIMEDOUT) {
            WARNLOG("%s: timeout waiting for restart flag, forcing", context);
            runtime->restarting = false;
            break;
        }
    }
    StopRuntimeLocked(runtime.get());
    runtime->stopping = false;
}

PluginInfo PluginRuntimeManager::BuildPluginInfo(const RuntimeState& runtime) const
{
    PluginInfo info;
    info.pluginId = runtime.manifest.pluginId;
    info.pluginVersion = runtime.manifest.pluginVersion;
    info.displayName = runtime.manifest.displayName;
    info.algorithms = runtime.manifest.algorithms;
    return info;
}

bool PluginRuntimeManager::DoLaunchAndHandshake(RuntimeState* runtime)
{
    // 选择启动路径：
    // 1. library + PluginHost → 通用宿主进程 + .so
    // 2. library 但无 PluginHost → 回退到 entry（向后兼容）
    // 3. 无 library → 直接启动 entry（旧行为）
    PluginProcessLauncher::LaunchOptions launchOpts;

    if (runtime->manifest.hasLibrary) {
        launchOpts = PluginProcessLauncher::LaunchOptions::ForEntry(m_pluginHostPath, runtime->manifest.pluginBaseDir);
        launchOpts.extraArgs.push_back(runtime->manifest.libraryPath);
    } else if (!runtime->manifest.entryPath.empty()) {
        launchOpts = PluginProcessLauncher::LaunchOptions::ForEntry(runtime->manifest.entryPath,
                                                                    runtime->manifest.pluginBaseDir);
    } else {
        ERRLOG("No launch path available for plugin=%s (no PluginHost and no entry)",
               runtime->manifest.pluginId.c_str());
        return false;
    }

    launchOpts.startupTimeoutMs = kPluginHandshakeWindowMs;

    auto launchResult = PluginProcessLauncher::Launch(launchOpts);
    if (!launchResult.ok()) {
        ERRLOG("Failed to launch plugin=%s: %s", runtime->manifest.pluginId.c_str(), launchResult.error.c_str());
        return false;
    }

    auto client = BuildClient(launchResult.endpoint);
    if (client == nullptr) {
        PluginProcessLauncher::Terminate(launchResult.pid);
        return false;
    }

    if (!Handshake(runtime, client)) {
        PluginProcessLauncher::Terminate(launchResult.pid);
        return false;
    }

    runtime->pid = launchResult.pid;
    runtime->client = client;
    return true;
}

bool PluginRuntimeManager::Handshake(RuntimeState* runtime, const std::shared_ptr<RuntimeClient>& client) const
{
    // 插件可能稍晚就绪：在窗口内轮询 Handshake，校验 id/version/protocol 及 algorithms 集合。
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kPluginHandshakeWindowMs);
    while (std::chrono::steady_clock::now() < deadline) {
        dcp::plugin::v1::PluginHandshakeRequest request;
        request.set_protocol_version(kPluginProtocolVersion);
        dcp::plugin::v1::PluginHandshakeResponse response;
        brpc::Controller cntl;
        cntl.set_timeout_ms(kPluginHandshakeRpcTimeoutMs);
        client->stub->Handshake(&cntl, &request, &response, nullptr);
        if (!cntl.Failed() && response.code() == 0) {
            if (response.protocol_version() != runtime->manifest.protocolVersion ||
                response.plugin_id() != runtime->manifest.pluginId ||
                response.plugin_version() != runtime->manifest.pluginVersion) {
                WARNLOG("Plugin handshake mismatch: plugin=%s", runtime->manifest.pluginId.c_str());
                return false;
            }
            if (!ValidateHandshakeAlgorithms(runtime, response)) {
                WARNLOG("Plugin handshake algorithms mismatch: plugin=%s", runtime->manifest.pluginId.c_str());
                return false;
            }
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    WARNLOG("Plugin handshake timed out: plugin=%s", runtime->manifest.pluginId.c_str());
    return false;
}

bool PluginRuntimeManager::EnsureRuntimeHealthy(RuntimeState* runtime)
{
    std::unique_lock<bthread::Mutex> lock(runtime->mutex);
    while (runtime->restarting) {
        if (runtime->cv.wait_for(lock, kPluginThreadCoordTimeoutMs * 1000L) == ETIMEDOUT) {
            WARNLOG("EnsureRuntimeHealthy: timeout waiting for restart, forcing");
            runtime->restarting = false;
            break;
        }
    }
    if (runtime->stopping) {
        WARNLOG("EnsureRuntimeHealthy: plugin=%s is stopping", runtime->manifest.pluginId.c_str());
        return false;
    }
    if (runtime->client != nullptr && PluginProcessLauncher::IsAlive(runtime->pid)) {
        return true;
    }
    lock.unlock();
    return RestartRuntime(runtime);
}

bool PluginRuntimeManager::RestartRuntime(RuntimeState* runtime)
{
    {
        std::unique_lock<bthread::Mutex> lock(runtime->mutex);
        while (runtime->restarting) {
            if (runtime->cv.wait_for(lock, kPluginThreadCoordTimeoutMs * 1000L) == ETIMEDOUT) {
                WARNLOG("RestartRuntime: timeout waiting for restart flag, forcing");
                runtime->restarting = false;
                break;
            }
        }
        if (runtime->stopping) {
            WARNLOG("RestartRuntime: plugin=%s is stopping", runtime->manifest.pluginId.c_str());
            return false;
        }
        if (runtime->client != nullptr && PluginProcessLauncher::IsAlive(runtime->pid)) {
            return true;
        }
        runtime->restarting = true;
        StopRuntimeLocked(runtime);
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(kPluginRestartWaitMs));

    // 释放锁后执行耗时 I/O，避免长时间阻塞其他线程
    if (!DoLaunchAndHandshake(runtime)) {
        ERRLOG("Failed to relaunch plugin=%s", runtime->manifest.pluginId.c_str());
        std::unique_lock<bthread::Mutex> lock(runtime->mutex);
        runtime->restarting = false;
        runtime->cv.notify_all();
        return false;
    }

    {
        std::unique_lock<bthread::Mutex> lock(runtime->mutex);
        runtime->restarting = false;
        runtime->cv.notify_all();
    }
    return true;
}

void PluginRuntimeManager::StopRuntimeLocked(RuntimeState* runtime)
{
    runtime->client.reset();
    if (runtime->pid <= 0) {
        return;
    }
    PluginProcessLauncher::Terminate(runtime->pid);
    runtime->pid = -1;
}

bool PluginRuntimeManager::ValidateHandshakeAlgorithms(const RuntimeState* runtime,
                                                       const dcp::plugin::v1::PluginHandshakeResponse& response) const
{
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

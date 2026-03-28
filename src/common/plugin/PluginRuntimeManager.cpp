/**
 * @file PluginRuntimeManager.cpp
 * @brief brpc 插件进程管理器实现
 */

#include "PluginRuntimeManager.h"

#include <arpa/inet.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <cstring>
#include <thread>

#include <brpc/controller.h>

#include "utils/log.h"

namespace dcp {
namespace {

constexpr int kPluginProtocolVersion = 1;
constexpr int kPluginHandshakeTimeoutMs = 3000;
constexpr int kPluginTransportErrorCode = 7001;
constexpr int kPluginRestartWaitMs = 100;

bool IsProcessAlive(pid_t pid) {
    if (pid <= 0) return false;
    return kill(pid, 0) == 0;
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

    for (const auto& manifest : manifests) {
        auto runtime = std::make_unique<RuntimeEntry>();
        runtime->manifest = manifest;
        if (!StartRuntime(runtime.get())) {
            WARNLOG("Failed to start plugin runtime: plugin=%s", manifest.pluginId.c_str());
            continue;
        }

        for (const auto& algorithm : runtime->manifest.algorithms) {
            if (m_algorithmIndex.count(algorithm) > 0) {
                WARNLOG("Duplicate algorithm '%s', skipping plugin %s",
                        algorithm.c_str(), runtime->manifest.pluginId.c_str());
                StopRuntime(runtime.get());
                runtime.reset();
                break;
            }
        }
        if (!runtime) continue;

        RuntimeEntry* raw = runtime.get();
        m_runtimes.push_back(std::move(runtime));
        for (const auto& algorithm : raw->manifest.algorithms) {
            m_algorithmIndex[algorithm] = raw;
        }
        INFOLOG("Plugin runtime ready: plugin=%s, endpoint=%s",
                raw->manifest.pluginId.c_str(), raw->endpoint.c_str());
    }

    return !m_algorithmIndex.empty();
}

void PluginRuntimeManager::StopAll() {
    for (auto& runtime : m_runtimes) {
        StopRuntime(runtime.get());
    }
    m_runtimes.clear();
    m_algorithmIndex.clear();
}

bool PluginRuntimeManager::HasAlgorithm(const std::string& algorithm) const {
    return m_algorithmIndex.count(algorithm) > 0;
}

std::vector<std::string> PluginRuntimeManager::ListAlgorithms() const {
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
                                   PluginExecutionResult* result) {
    if (result == nullptr) return false;
    auto it = m_algorithmIndex.find(algorithm);
    if (it == m_algorithmIndex.end()) {
        result->code = 404;
        result->message = "unknown algorithm: " + algorithm;
        return false;
    }

    RuntimeEntry* runtime = it->second;
    if (!EnsureRuntimeHealthy(runtime)) {
        result->code = kPluginTransportErrorCode;
        result->message = "plugin runtime unavailable";
        return false;
    }

    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_request_id(requestId);
    request.set_algorithm(algorithm);
    request.set_payload_json(payloadJson);
    request.set_timeout_ms(runtime->manifest.defaultTimeoutMs);

    dcp::plugin::v1::PluginExecuteResponse response;
    brpc::Controller cntl;
    cntl.set_timeout_ms(runtime->manifest.defaultTimeoutMs);
    runtime->stub->Execute(&cntl, &request, &response, nullptr);
    if (cntl.Failed()) {
        WARNLOG("Plugin Execute failed: plugin=%s, err=%s",
                runtime->manifest.pluginId.c_str(), cntl.ErrorText().c_str());
        RestartRuntime(runtime);
        result->code = kPluginTransportErrorCode;
        result->message = cntl.ErrorText();
        return false;
    }

    result->code = response.code();
    result->message = response.message();
    result->resultType = response.result_type();
    result->resultData = response.result_data();
    result->resultExtension = response.result_extension();
    return true;
}

int PluginRuntimeManager::AllocatePort() const {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;

    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    socklen_t len = sizeof(addr);
    if (getsockname(fd, reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        close(fd);
        return -1;
    }
    const int port = ntohs(addr.sin_port);
    close(fd);
    return port;
}

bool PluginRuntimeManager::StartRuntime(RuntimeEntry* runtime) {
    const int port = AllocatePort();
    if (port <= 0) {
        ERRLOG("Failed to allocate plugin port: plugin=%s", runtime->manifest.pluginId.c_str());
        return false;
    }

    runtime->endpoint = "127.0.0.1:" + std::to_string(port);

    pid_t pid = fork();
    if (pid < 0) {
        ERRLOG("fork failed for plugin=%s: %s",
               runtime->manifest.pluginId.c_str(), strerror(errno));
        return false;
    }

    if (pid == 0) {
        std::string endpointArg = "--listen_endpoint=" + runtime->endpoint;
        execl(runtime->manifest.entryPath.c_str(),
              runtime->manifest.entryPath.c_str(),
              endpointArg.c_str(),
              static_cast<char*>(nullptr));
        _exit(127);
    }

    runtime->pid = pid;
    if (!InitChannel(runtime) || !Handshake(runtime)) {
        StopRuntime(runtime);
        return false;
    }
    return true;
}

bool PluginRuntimeManager::InitChannel(RuntimeEntry* runtime) const {
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.connect_timeout_ms = 500;
    options.timeout_ms = 1000;
    options.max_retry = 0;
    if (runtime->channel.Init(runtime->endpoint.c_str(), &options) != 0) {
        WARNLOG("Failed to init plugin channel: endpoint=%s", runtime->endpoint.c_str());
        return false;
    }
    runtime->stub = std::make_unique<dcp::plugin::v1::PluginRuntimeService_Stub>(&runtime->channel);
    return true;
}

bool PluginRuntimeManager::Handshake(RuntimeEntry* runtime) const {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(kPluginHandshakeTimeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        dcp::plugin::v1::PluginHandshakeRequest request;
        request.set_protocol_version(kPluginProtocolVersion);
        dcp::plugin::v1::PluginHandshakeResponse response;
        brpc::Controller cntl;
        cntl.set_timeout_ms(500);
        runtime->stub->Handshake(&cntl, &request, &response, nullptr);
        if (!cntl.Failed() && response.code() == 0) {
            if (response.protocol_version() != runtime->manifest.protocolVersion ||
                response.plugin_id() != runtime->manifest.pluginId ||
                response.plugin_version() != runtime->manifest.pluginVersion) {
                WARNLOG("Plugin handshake mismatch: plugin=%s", runtime->manifest.pluginId.c_str());
                return false;
            }
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    WARNLOG("Plugin handshake timed out: plugin=%s", runtime->manifest.pluginId.c_str());
    return false;
}

bool PluginRuntimeManager::RestartRuntime(RuntimeEntry* runtime) {
    StopRuntime(runtime);
    std::this_thread::sleep_for(std::chrono::milliseconds(kPluginRestartWaitMs));
    return StartRuntime(runtime);
}

bool PluginRuntimeManager::EnsureRuntimeHealthy(RuntimeEntry* runtime) {
    if (IsProcessAlive(runtime->pid)) return true;
    return RestartRuntime(runtime);
}

void PluginRuntimeManager::StopRuntime(RuntimeEntry* runtime) {
    runtime->stub.reset();
    if (runtime->pid <= 0) return;

    kill(runtime->pid, SIGTERM);
    for (int i = 0; i < 20; ++i) {
        int status = 0;
        pid_t rc = waitpid(runtime->pid, &status, WNOHANG);
        if (rc == runtime->pid) {
            runtime->pid = -1;
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    kill(runtime->pid, SIGKILL);
    waitpid(runtime->pid, nullptr, 0);
    runtime->pid = -1;
}

}  // namespace dcp

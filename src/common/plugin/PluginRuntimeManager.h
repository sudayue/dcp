/**
 * @file PluginRuntimeManager.h
 * @brief brpc 插件进程管理器
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H
#define DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H

#include <condition_variable>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <brpc/channel.h>

#include "PluginManifest.h"
#include "PluginRuntime.h"

namespace dcp {

class PluginRuntimeManager : public PluginRuntime {
public:
    PluginRuntimeManager();
    ~PluginRuntimeManager() override;

    PluginRuntimeManager(const PluginRuntimeManager&) = delete;
    PluginRuntimeManager& operator=(const PluginRuntimeManager&) = delete;

    bool LoadFromDirectory(const std::string& pluginRootDir) override;
    void StopAll() override;
    bool HasAlgorithm(const std::string& algorithm) const override;
    std::vector<std::string> ListAlgorithms() const override;
    bool Execute(const std::string& algorithm,
                 const std::string& requestId,
                 const std::string& payloadJson,
                 const std::string& outputDir,
                 PluginExecutionResult* result) override;

private:
    struct RuntimeClient {
        std::string endpoint;
        brpc::Channel channel;
        std::unique_ptr<dcp::plugin::v1::PluginRuntimeService_Stub> stub;
    };

    struct RuntimeState {
        PluginManifest manifest;
        pid_t pid = -1;
        bool restarting = false;
        bool stopping = false;
        uint64_t generation = 0;
        std::mutex mutex;
        std::condition_variable cv;
        std::shared_ptr<RuntimeClient> client;
    };

    bool StartRuntimeLocked(RuntimeState* runtime);
    std::shared_ptr<RuntimeClient> BuildClient(const std::string& endpoint) const;
    bool Handshake(RuntimeState* runtime, const std::shared_ptr<RuntimeClient>& client) const;
    bool EnsureRuntimeHealthy(RuntimeState* runtime);
    bool RestartRuntime(RuntimeState* runtime);
    void StopRuntimeLocked(RuntimeState* runtime);
    bool ValidateHandshakeAlgorithms(const RuntimeState* runtime,
                                     const dcp::plugin::v1::PluginHandshakeResponse& response) const;

    mutable std::mutex m_managerMutex;
    bool m_stopping = false;
    std::vector<std::shared_ptr<RuntimeState>> m_runtimes;
    std::unordered_map<std::string, std::shared_ptr<RuntimeState>> m_algorithmIndex;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H

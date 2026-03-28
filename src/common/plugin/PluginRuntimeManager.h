/**
 * @file PluginRuntimeManager.h
 * @brief brpc 插件进程管理器
 */

#ifndef DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H
#define DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H

#include <memory>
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
                 PluginExecutionResult* result) override;

private:
    struct RuntimeEntry {
        PluginManifest manifest;
        pid_t pid = -1;
        std::string endpoint;
        brpc::Channel channel;
        std::unique_ptr<dcp::plugin::v1::PluginRuntimeService_Stub> stub;
    };

    int AllocatePort() const;
    bool StartRuntime(RuntimeEntry* runtime);
    bool InitChannel(RuntimeEntry* runtime) const;
    bool Handshake(RuntimeEntry* runtime) const;
    bool RestartRuntime(RuntimeEntry* runtime);
    bool EnsureRuntimeHealthy(RuntimeEntry* runtime);
    void StopRuntime(RuntimeEntry* runtime);

    std::vector<std::unique_ptr<RuntimeEntry>> m_runtimes;
    std::unordered_map<std::string, RuntimeEntry*> m_algorithmIndex;
};

}  // namespace dcp

#endif  // DCP_COMMON_PLUGIN_PLUGIN_RUNTIME_MANAGER_H

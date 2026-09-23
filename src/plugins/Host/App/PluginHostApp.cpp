/**
 * @file PluginHostApp.cpp
 * @brief PluginHost 正式服务生命周期实现（IPlugin 插件加载与 startup fd 上报）
 */

#include "plugins/Host/App/PluginHostApp.h"

#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>

#include "Log/Log.h"
#include "plugins/Core/PluginExecutionState.h"
#include "plugins/Host/Executor/HostExecutor.h"

namespace dcp {

PluginHostApp::PluginHostApp(PluginHostAppOptions options)
    : plugin::PluginHostAppBase(std::move(options.process)), m_startupNotifyFd(options.startupNotifyFd)
{
}

PluginHostApp::~PluginHostApp()
{
    Stop();
}

bool PluginHostApp::LoadExecutorLocked(const PluginProcessConfig& config,
                                       plugin::PluginHostAppBase::LoadedExecutor* loaded)
{
    std::string loadError;
    auto executor = plugin::HostExecutor::Load(config.packageDir, m_components.resolver.get(), loadError);
    if (!executor) {
        ERRLOG("Host 插件加载失败: dir=%s error=%s", config.packageDir.c_str(), loadError.c_str());
        return false;
    }
    if (executor->ProtocolVersion() != static_cast<int>(config.protocolVersion)) {
        ERRLOG("Host 协议版本与进程配置不一致: package=%d config=%u", executor->ProtocolVersion(),
               config.protocolVersion);
        return false;
    }
    loaded->version = executor->PluginVersion();
    loaded->maxRunning = static_cast<std::size_t>(executor->MaxConcurrency());
    loaded->maxQueued = static_cast<std::size_t>(executor->MaxQueueDepth());
    loaded->maxPayloadBytes = executor->MaxPayloadBytes();
    loaded->maxResultBytes = std::min(static_cast<std::size_t>(executor->MaxResultSizeMb()) * 1024 * 1024,
                                      plugin::PluginExecutionLimits{}.maxResultBytes);
    loaded->executionTimeoutMs = executor->DefaultTimeoutMs();
    loaded->executor = std::move(executor);
    return true;
}

bool PluginHostApp::OnServerStartedLocked()
{
    if (m_startupNotifyFd < 0) {
        return true;
    }
    const std::string message = m_processConfig.advertiseEndpoint + "\n";
    const ssize_t written = write(m_startupNotifyFd, message.data(), message.size());
    if (written < 0 || static_cast<std::size_t>(written) != message.size()) {
        ERRLOG("通过 fd %d 上报 endpoint 失败", m_startupNotifyFd);
        return false;
    }
    close(m_startupNotifyFd);
    m_startupNotifyFd = -1;
    return true;
}

void PluginHostApp::OnResetExtrasLocked()
{
    if (m_startupNotifyFd >= 0) {
        close(m_startupNotifyFd);
        m_startupNotifyFd = -1;
    }
}

const char* PluginHostApp::HostDisplayName() const
{
    return "PluginHost";
}

}  // namespace dcp

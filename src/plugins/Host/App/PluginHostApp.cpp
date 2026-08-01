/**
 * @file PluginHostApp.cpp
 * @brief PluginHost（框架插件宿主）进程生命周期管理实现
 */

#include "plugins/Host/App/PluginHostApp.h"

#include <unistd.h>

#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <brpc/server.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "plugin_registration.pb.h"
#include "plugins/Core/PluginRuntime.h"
#include "plugins/Core/RegistrationSession.h"
#include "plugins/Host/Executor/HostExecutor.h"
#include "plugins/Identity/PluginIdentityResolver.h"

namespace dcp {

struct PluginHostApp::Impl
{
    PluginHostAppOptions options;
    std::unique_ptr<plugin::PluginIdentityResolver> resolver;
    std::unique_ptr<plugin::PluginRuntime> runtime;
    std::unique_ptr<brpc::Server> server;
    std::unique_ptr<RegistrationSession> registrationSession;
    std::string actualEndpoint;
    bool started = false;
};

PluginHostApp::PluginHostApp(const PluginHostAppOptions& options) : m_impl(std::make_unique<Impl>())
{
    m_impl->options = options;
}

PluginHostApp::~PluginHostApp()
{
    Stop();
}

bool PluginHostApp::Start()
{
    if (m_impl->started) {
        return true;
    }

    // 加载 Host 插件执行器
    m_impl->resolver = std::make_unique<plugin::PluginIdentityResolver>(m_impl->options.pluginDbPath);
    std::string loadError;
    auto executor = plugin::HostExecutor::Load(m_impl->options.pluginDir, m_impl->resolver.get(), loadError);
    if (!executor) {
        ERRLOG("Host 插件加载失败: dir=%s error=%s", m_impl->options.pluginDir.c_str(), loadError.c_str());
        return false;
    }

    const std::int64_t pluginId = executor->Descriptor().identity.pluginId;
    const std::string routeKey = "host/" + std::to_string(pluginId);
    const std::string instanceId = GenerateUuidV4();
    const std::string pluginVersion = executor->PluginVersion();
    const std::string contractDigest = executor->Descriptor().contractDigest;
    const int protocolVersion = executor->ProtocolVersion();
    const std::vector<std::string> capabilities = executor->Descriptor().capabilities;

    plugin::PluginRuntimeOptions runtimeOptions;
    runtimeOptions.routeKey = routeKey;
    runtimeOptions.instanceId = instanceId;
    runtimeOptions.pluginVersion = pluginVersion;
    runtimeOptions.maxRunning = static_cast<std::size_t>(executor->MaxConcurrency());
    runtimeOptions.maxQueued = static_cast<std::size_t>(executor->MaxQueueDepth());
    runtimeOptions.maxPayloadBytes = executor->MaxPayloadBytes();
    m_impl->runtime = std::make_unique<plugin::PluginRuntime>(std::move(executor), std::move(runtimeOptions));

    m_impl->server = std::make_unique<brpc::Server>();
    if (m_impl->server->AddService(m_impl->runtime.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("Failed to add service");
        return false;
    }

    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;

    if (m_impl->server->Start(m_impl->options.listenEndpoint.c_str(), &serverOptions) != 0) {
        ERRLOG("Failed to start server on %s", m_impl->options.listenEndpoint.c_str());
        return false;
    }
    m_impl->actualEndpoint = butil::endpoint2str(m_impl->server->listen_address()).c_str();

    // 通知父进程
    if (m_impl->options.startupNotifyFd >= 0) {
        const auto addr = m_impl->server->listen_address();
        const std::string endpoint = "127.0.0.1:" + std::to_string(addr.port);
        const std::string message = endpoint + "\n";
        if (write(m_impl->options.startupNotifyFd, message.data(), message.size()) < 0) {
            ERRLOG("Failed to report endpoint via fd %d", m_impl->options.startupNotifyFd);
            return false;
        }
        close(m_impl->options.startupNotifyFd);
        m_impl->options.startupNotifyFd = -1;
    }

    INFOLOG("Plugin %s v%s listening on %s", routeKey.c_str(), pluginVersion.c_str(),
            m_impl->actualEndpoint.c_str());

    // 自注册到 Worker
    if (!m_impl->options.workerEndpoint.empty()) {
        std::string advertisedEndpoint = m_impl->actualEndpoint;
        if (advertisedEndpoint.rfind("0.0.0.0:", 0) == 0) {
            const int actualPort = m_impl->server->listen_address().port;
            advertisedEndpoint = "127.0.0.1:" + std::to_string(actualPort);
        }

        dcp::worker::v1::RegisterPluginRequest registrationRequest;
        registrationRequest.set_route_key(routeKey);
        registrationRequest.set_instance_id(instanceId);
        registrationRequest.set_rpc_endpoint(advertisedEndpoint);
        registrationRequest.set_protocol_version(static_cast<std::uint32_t>(protocolVersion));
        registrationRequest.set_plugin_version(pluginVersion);
        registrationRequest.set_metadata_digest(contractDigest);
        auto* pluginDescriptorProto = registrationRequest.mutable_plugin_descriptor();
        pluginDescriptorProto->set_plugin_id(pluginId);
        pluginDescriptorProto->set_type(dcp::v1::PLUGIN_TYPE_HOST);
        for (const auto& algorithm : capabilities) {
            pluginDescriptorProto->mutable_host()->add_capabilities(algorithm);
        }

        RegistrationSessionOptions sessionOptions;
        sessionOptions.registrationRequest.CopyFrom(registrationRequest);
        sessionOptions.workerEndpoint = m_impl->options.workerEndpoint;
        m_impl->registrationSession = std::make_unique<RegistrationSession>(std::move(sessionOptions));
        if (!m_impl->registrationSession->Start()) {
            WARNLOG("初始注册失败，将在后台持续重试: route_key=%s", routeKey.c_str());
        }
    }

    m_impl->started = true;
    return true;
}

void PluginHostApp::RunUntilAskedToQuit()
{
    if (m_impl->server && m_impl->started) {
        m_impl->server->RunUntilAskedToQuit();
    }
}

void PluginHostApp::Stop()
{
    if (!m_impl->started) {
        return;
    }
    m_impl->started = false;
    if (m_impl->registrationSession) {
        m_impl->registrationSession->Stop();
        m_impl->registrationSession.reset();
    }
    if (m_impl->runtime) {
        m_impl->runtime->Stop();
    }
    m_impl->server.reset();
    m_impl->runtime.reset();
    m_impl->resolver.reset();
}

}  // namespace dcp

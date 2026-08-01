/**
 * @file ModelHostApp.cpp
 * @brief ModelHost 插件进程生命周期管理实现
 */

#include "plugins/Model/App/ModelHostApp.h"

#include <csignal>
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
#include "plugins/Identity/PluginIdentityResolver.h"
#include "plugins/Model/Executor/ModelExecutor.h"
#include "plugins/PluginConstants.h"

namespace dcp {

struct ModelHostApp::Impl
{
    ModelHostAppOptions options;
    std::unique_ptr<plugin::PluginIdentityResolver> resolver;
    std::unique_ptr<plugin::PluginRuntime> runtime;
    std::unique_ptr<brpc::Server> server;
    std::unique_ptr<RegistrationSession> registrationSession;
    std::string actualEndpoint;
    bool started = false;
};

ModelHostApp::ModelHostApp(const ModelHostAppOptions& options) : m_impl(std::make_unique<Impl>())
{
    m_impl->options = options;
}

ModelHostApp::~ModelHostApp()
{
    Stop();
}

bool ModelHostApp::Start()
{
    if (m_impl->started) {
        return true;
    }

    // 加载模型执行器
    std::string loadError;
    if (!m_impl->options.pluginDbPath.empty()) {
        m_impl->resolver = std::make_unique<plugin::PluginIdentityResolver>(m_impl->options.pluginDbPath);
    }

    auto executor =
        plugin::ModelExecutor::Load(m_impl->options.modelDir, m_impl->resolver.get(), loadError);
    if (!executor) {
        ERRLOG("模型加载失败: dir=%s error=%s", m_impl->options.modelDir.c_str(), loadError.c_str());
        return false;
    }

    const auto& descriptor = executor->Descriptor();
    if (descriptor.identity.pluginId <= 0) {
        ERRLOG("plugin_id 解析失败: model_dir=%s plugin_db=%s", m_impl->options.modelDir.c_str(),
               m_impl->options.pluginDbPath.c_str());
        return false;
    }

    const std::int64_t pluginId = descriptor.identity.pluginId;
    const std::string instanceId = GenerateUuidV4();
    const std::string routeKey = "model/" + std::to_string(pluginId);
    const std::string runtimeVersion = executor->RuntimeVersion();
    const std::string metadataDigest = descriptor.contractDigest;
    const std::string modelInfoJson = descriptor.modelInfoJson;
    const std::vector<std::string> algorithms = descriptor.capabilities;

    plugin::PluginRuntimeOptions runtimeOptions;
    runtimeOptions.routeKey = routeKey;
    runtimeOptions.instanceId = instanceId;
    runtimeOptions.pluginVersion = runtimeVersion;
    runtimeOptions.maxRunning = executor->MaxConcurrency();
    runtimeOptions.maxQueued = executor->MaxQueueDepth();
    runtimeOptions.maxPayloadBytes = executor->MaxPayloadBytes();
    m_impl->runtime = std::make_unique<plugin::PluginRuntime>(std::move(executor), std::move(runtimeOptions));

    m_impl->server = std::make_unique<brpc::Server>();
    if (m_impl->server->AddService(m_impl->runtime.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("向 brpc Server 添加模型服务失败");
        return false;
    }

    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;

    if (m_impl->server->Start(m_impl->options.listenEndpoint.c_str(), &serverOptions) != 0) {
        ERRLOG("启动模型服务监听失败: endpoint=%s", m_impl->options.listenEndpoint.c_str());
        return false;
    }
    m_impl->actualEndpoint = butil::endpoint2str(m_impl->server->listen_address()).c_str();
    INFOLOG("ModelHost %s v%s listening on %s", routeKey.c_str(), runtimeVersion.c_str(),
            m_impl->actualEndpoint.c_str());

    // 自注册到 Worker
    if (!m_impl->options.registerTo.empty()) {
        const std::string advertisedEndpoint =
            m_impl->options.advertiseEndpoint.empty() ? m_impl->actualEndpoint : m_impl->options.advertiseEndpoint;

        dcp::worker::v1::RegisterPluginRequest registrationRequest;
        registrationRequest.set_route_key(routeKey);
        registrationRequest.set_instance_id(instanceId);
        registrationRequest.set_rpc_endpoint(advertisedEndpoint);
        registrationRequest.set_protocol_version(kPluginProtocolVersion);
        registrationRequest.set_plugin_version(runtimeVersion);
        registrationRequest.set_metadata_digest(metadataDigest);
        auto* pluginDescriptorProto = registrationRequest.mutable_plugin_descriptor();
        pluginDescriptorProto->set_plugin_id(pluginId);
        pluginDescriptorProto->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
        if (!algorithms.empty()) {
            pluginDescriptorProto->mutable_model()->set_algorithm(algorithms.front());
        }
        registrationRequest.set_model_info_json(modelInfoJson);

        RegistrationSessionOptions sessionOptions;
        sessionOptions.registrationRequest.CopyFrom(registrationRequest);
        sessionOptions.workerEndpoint = m_impl->options.registerTo;
        m_impl->registrationSession = std::make_unique<RegistrationSession>(std::move(sessionOptions));
        if (!m_impl->registrationSession->Start()) {
            WARNLOG("初始注册失败，将在后台持续重试: route_key=%s", routeKey.c_str());
        }
    }

    m_impl->started = true;
    return true;
}

void ModelHostApp::RunUntilAskedToQuit()
{
    if (m_impl->server && m_impl->started) {
        m_impl->server->RunUntilAskedToQuit();
    }
}

void ModelHostApp::Stop()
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

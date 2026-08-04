/**
 * @file ModelHostApp.cpp
 * @brief ModelHost 正式服务生命周期实现
 */

#include "plugins/Model/App/ModelHostApp.h"

#include <unistd.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <stdexcept>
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

namespace dcp {

struct ModelHostApp::Impl
{
    explicit Impl(ModelHostAppOptions appOptions) : options(std::move(appOptions)) {}

    void Reset()
    {
        if (registrationSession) {
            registrationSession->Stop();
            registrationSession.reset();
        }
        if (server) {
            server->Stop(0);
            server->Join();
            server.reset();
        }
        if (runtime) {
            runtime->Stop();
            runtime.reset();
        }
        resolver.reset();
        started = false;
    }

    ModelHostAppOptions options;
    std::unique_ptr<plugin::PluginIdentityResolver> resolver;
    std::unique_ptr<plugin::PluginRuntime> runtime;
    std::unique_ptr<brpc::Server> server;
    std::unique_ptr<RegistrationSession> registrationSession;
    bool started = false;
};

ModelHostApp::ModelHostApp(ModelHostAppOptions options) : m_impl(std::make_unique<Impl>(std::move(options))) {}

ModelHostApp::~ModelHostApp()
{
    Stop();
}

bool ModelHostApp::Start()
{
    if (m_impl->started) {
        return true;
    }

    const auto rollback = [this]() {
        m_impl->Reset();
        return false;
    };

    try {
        const auto& config = m_impl->options.process;
        ValidatePluginProcessConfig(config);
        if (config.packageDir.empty() || config.pluginDbPath.empty() || config.listenEndpoint.empty()) {
            throw std::runtime_error("ModelHost 服务模式必须配置 package_dir、plugin.db 与 listen_endpoint");
        }

        m_impl->resolver = std::make_unique<plugin::PluginIdentityResolver>(config.pluginDbPath);
        std::string loadError;
        auto executor = plugin::ModelExecutor::Load(config.packageDir, m_impl->resolver.get(), loadError);
        if (!executor) {
            ERRLOG("模型加载或 plugin_id 解析失败: dir=%s error=%s", config.packageDir.c_str(), loadError.c_str());
            return rollback();
        }

        const auto& descriptor = executor->Descriptor();
        if (descriptor.identity.pluginId <= 0) {
            ERRLOG("plugin_id 解析失败: model_dir=%s plugin_db=%s", config.packageDir.c_str(),
                   config.pluginDbPath.c_str());
            return rollback();
        }

        const std::int64_t pluginId = descriptor.identity.pluginId;
        const std::string instanceId = GenerateUuidV4();
        const std::string routeKey = "model/" + std::to_string(pluginId);
        const std::string runtimeVersion = executor->RuntimeVersion();
        const std::string metadataDigest = descriptor.contractDigest;
        const std::string modelInfoJson = descriptor.modelInfoJson;
        const std::vector<std::string> algorithms = descriptor.capabilities;

        plugin::PluginRuntimeOptions runtimeOptions;
        runtimeOptions.instanceId = instanceId;
        runtimeOptions.maxRunning = config.maxRunning == 0 ? executor->MaxConcurrency() : config.maxRunning;
        runtimeOptions.maxQueued = config.maxQueued == 0 ? executor->MaxQueueDepth() : config.maxQueued;
        runtimeOptions.maxPayloadBytes = executor->MaxPayloadBytes();
        m_impl->runtime = std::make_unique<plugin::PluginRuntime>(std::move(executor), std::move(runtimeOptions));

        m_impl->server = std::make_unique<brpc::Server>();
        if (m_impl->server->AddService(m_impl->runtime.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            ERRLOG("向 brpc Server 添加模型服务失败");
            return rollback();
        }

        brpc::ServerOptions serverOptions;
        serverOptions.idle_timeout_sec = -1;
        serverOptions.num_threads = static_cast<int>(config.workerThreads);
        if (m_impl->server->Start(config.listenEndpoint.c_str(), &serverOptions) != 0) {
            ERRLOG("启动模型服务监听失败: endpoint=%s", config.listenEndpoint.c_str());
            return rollback();
        }
        INFOLOG("ModelHost %s v%s listening on %s", routeKey.c_str(), runtimeVersion.c_str(),
                config.listenEndpoint.c_str());

        if (!config.workerEndpoint.empty()) {
            dcp::worker::v1::RegisterPluginRequest request;
            request.set_instance_id(instanceId);
            request.set_rpc_endpoint(config.advertiseEndpoint);
            request.set_protocol_version(config.protocolVersion);
            request.set_process_id(static_cast<std::int64_t>(getpid()));
            auto* pluginDescriptor = request.mutable_plugin_descriptor();
            pluginDescriptor->set_plugin_id(pluginId);
            pluginDescriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
            pluginDescriptor->set_contract_digest(metadataDigest);
            if (!algorithms.empty()) {
                pluginDescriptor->mutable_model()->set_algorithm(algorithms.front());
            }
            if (!modelInfoJson.empty()) {
                pluginDescriptor->mutable_model()->set_model_info_json(modelInfoJson);
            }

            RegistrationSessionOptions sessionOptions;
            sessionOptions.registrationRequest.CopyFrom(request);
            sessionOptions.workerEndpoint = config.workerEndpoint;
            sessionOptions.fallbackLeaseTtl = config.leaseTtl;
            sessionOptions.renewIntervalOverride = config.renewInterval;
            m_impl->registrationSession = std::make_unique<RegistrationSession>(std::move(sessionOptions));
            if (!m_impl->registrationSession->Start()) {
                WARNLOG("初始注册失败，将在后台持续重试: route_key=%s", routeKey.c_str());
            }
        }

        m_impl->started = true;
        return true;
    } catch (const std::exception& error) {
        ERRLOG("ModelHost 启动异常: %s", error.what());
    } catch (...) {
        ERRLOG("ModelHost 启动发生未知异常");
    }
    return rollback();
}

void ModelHostApp::RunUntilAskedToQuit()
{
    if (m_impl->started && m_impl->server) {
        m_impl->server->RunUntilAskedToQuit();
    }
}

void ModelHostApp::Stop()
{
    m_impl->Reset();
}

}  // namespace dcp

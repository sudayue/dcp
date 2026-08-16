/**
 * @file ModelHostApp.cpp
 * @brief ModelHost 正式服务生命周期实现
 */

#include "plugins/Model/App/ModelHostApp.h"

#include <unistd.h>

#include <cstdint>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <brpc/server.h>

#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "plugin_registration.pb.h"
#include "plugins/Core/PluginRuntime.h"
#include "plugins/Core/PluginRuntimeV2Adapter.h"
#include "plugins/Core/RegistrationSession.h"
#include "plugins/Identity/PluginIdentityResolver.h"
#include "plugins/Model/Executor/ModelExecutor.h"

namespace dcp {

struct ModelHostApp::Impl
{
    explicit Impl(ModelHostAppOptions appOptions) : options(std::move(appOptions)) {}

    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kStopping,
    };

    struct RuntimeInfo
    {
        PluginInfo plugin;
        std::string instanceId;
        std::string routeKey;
        std::string runtimeVersion;
        std::string contractDigest;
        std::string modelInfoJson;
        std::vector<std::string> capabilities;
    };

    bool BuildRuntimeLocked(RuntimeInfo* info)
    {
        const auto& config = options.process;
        ValidatePluginProcessConfig(config);
        if (config.packageDir.empty() || config.pluginDbPath.empty() || config.listenEndpoint.empty()) {
            throw std::runtime_error("ModelHost 服务模式必须配置 package_dir、plugin.db 与 listen_endpoint");
        }

        resolver = std::make_unique<plugin::PluginIdentityResolver>(config.pluginDbPath);
        std::string loadError;
        auto executor = plugin::ModelExecutor::Load(config.packageDir, resolver.get(), loadError);
        if (!executor) {
            ERRLOG("模型加载或 plugin_id 解析失败: dir=%s error=%s", config.packageDir.c_str(), loadError.c_str());
            return false;
        }

        const auto& descriptor = executor->Descriptor();
        if (!IsValidPluginKey(descriptor.identity.key)) {
            ERRLOG("PluginKey 解析失败: model_dir=%s plugin_db=%s", config.packageDir.c_str(),
                   config.pluginDbPath.c_str());
            return false;
        }

        info->plugin = descriptor.identity;
        info->instanceId = GenerateUuidV4();
        info->routeKey = MakeRouteKey(descriptor.identity.key);
        info->runtimeVersion = executor->RuntimeVersion();
        info->contractDigest = descriptor.contractDigest;
        info->modelInfoJson = descriptor.modelInfoJson;
        info->capabilities = descriptor.capabilities;

        plugin::PluginRuntimeOptions runtimeOptions;
        runtimeOptions.instanceId = info->instanceId;
        runtimeOptions.maxRunning = config.maxRunning == 0 ? executor->MaxConcurrency() : config.maxRunning;
        runtimeOptions.maxQueued = config.maxQueued == 0 ? executor->MaxQueueDepth() : config.maxQueued;
        runtimeOptions.maxPayloadBytes = executor->MaxPayloadBytes();
        runtime = std::make_unique<plugin::PluginRuntime>(std::move(executor), std::move(runtimeOptions));
        runtimeV2 = std::make_unique<plugin::PluginRuntimeV2Adapter>(*runtime);
        return true;
    }

    bool StartServerLocked()
    {
        server = std::make_shared<brpc::Server>();
        if (server->AddService(runtime.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            ERRLOG("向 brpc Server 添加模型服务失败");
            return false;
        }
        if (server->AddService(runtimeV2.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            ERRLOG("向 brpc Server 添加模型 v2 服务失败");
            return false;
        }

        brpc::ServerOptions serverOptions;
        serverOptions.idle_timeout_sec = -1;
        serverOptions.num_threads = static_cast<int>(options.process.workerThreads);
        if (server->Start(options.process.listenEndpoint.c_str(), &serverOptions) != 0) {
            ERRLOG("启动模型服务监听失败: endpoint=%s", options.process.listenEndpoint.c_str());
            return false;
        }
        serverStarted = true;
        return true;
    }

    void StartRegistrationLocked(const RuntimeInfo& info)
    {
        const auto& config = options.process;
        if (config.workerEndpoint.empty()) {
            return;
        }

        dcp::worker::v1::RegisterPluginRequest request;
        request.set_instance_id(info.instanceId);
        request.set_rpc_endpoint(config.advertiseEndpoint);
        request.set_protocol_version(config.protocolVersion);
        request.set_process_id(static_cast<std::int64_t>(getpid()));
        auto* descriptor = request.mutable_plugin_descriptor();
        descriptor->set_plugin_id(info.plugin.key.id);
        descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
        descriptor->set_contract_digest(info.contractDigest);
        if (!info.capabilities.empty()) {
            descriptor->mutable_model()->set_algorithm(info.capabilities.front());
        }
        if (!info.modelInfoJson.empty()) {
            descriptor->mutable_model()->set_model_info_json(info.modelInfoJson);
        }

        RegistrationSessionOptions sessionOptions;
        sessionOptions.registrationRequest.CopyFrom(request);
        sessionOptions.workerEndpoint = config.workerEndpoint;
        sessionOptions.plugin = info.plugin;
        sessionOptions.pluginEndpoint = config.advertiseEndpoint;
        sessionOptions.fallbackLeaseTtl = config.leaseTtl;
        sessionOptions.renewIntervalOverride = config.renewInterval;
        registrationSession = std::make_unique<RegistrationSession>(std::move(sessionOptions));
        if (!registrationSession->Start()) {
            WARNLOG("初始注册失败，将在后台持续重试: route_key=%s", info.routeKey.c_str());
        }
    }

    void ResetLocked()
    {
        if (registrationSession) {
            registrationSession->Stop();
            registrationSession.reset();
        }
        if (serverStarted && server) {
            server->Stop(0);
            server->Join();
        }
        serverStarted = false;
        server.reset();
        runtimeV2.reset();
        if (runtime) {
            runtime->Stop();
            runtime.reset();
        }
        resolver.reset();
    }

    ModelHostAppOptions options;
    std::unique_ptr<plugin::PluginIdentityResolver> resolver;
    std::unique_ptr<plugin::PluginRuntime> runtime;
    std::unique_ptr<plugin::PluginRuntimeV2Adapter> runtimeV2;
    std::shared_ptr<brpc::Server> server;
    std::unique_ptr<RegistrationSession> registrationSession;
    mutable std::mutex mutex;
    State state = State::kStopped;
    bool serverStarted = false;
};

ModelHostApp::ModelHostApp(ModelHostAppOptions options) : m_impl(std::make_unique<Impl>(std::move(options))) {}

ModelHostApp::~ModelHostApp()
{
    Stop();
}

bool ModelHostApp::Start()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->state == Impl::State::kRunning) {
        return true;
    }
    m_impl->state = Impl::State::kStarting;

    const auto rollback = [this]() {
        m_impl->ResetLocked();
        m_impl->state = Impl::State::kStopped;
        return false;
    };

    try {
        Impl::RuntimeInfo info;
        if (!m_impl->BuildRuntimeLocked(&info) || !m_impl->StartServerLocked()) {
            return rollback();
        }
        INFOLOG("ModelHost %s v%s listening on %s", info.routeKey.c_str(), info.runtimeVersion.c_str(),
                m_impl->options.process.listenEndpoint.c_str());
        m_impl->StartRegistrationLocked(info);
        m_impl->state = Impl::State::kRunning;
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
    std::shared_ptr<brpc::Server> server;
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (m_impl->state != Impl::State::kRunning) {
            return;
        }
        server = m_impl->server;
    }
    server->RunUntilAskedToQuit();
}

void ModelHostApp::Stop()
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->state == Impl::State::kStopped) {
        return;
    }
    m_impl->state = Impl::State::kStopping;
    m_impl->ResetLocked();
    m_impl->state = Impl::State::kStopped;
}

}  // namespace dcp

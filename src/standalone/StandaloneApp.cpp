/**
 * @file StandaloneApp.cpp
 * @brief 单机模式应用实现（统一架构）
 *
 * 复用 MasterServiceImpl，通过直接注入 WorkerComponent（作为 JobExecutor）实现本地执行。
 */

#include "StandaloneApp.h"
#include <memory>
#include <sstream>
#include <brpc/server.h>
#include "Config/AppConfig.h"
#include "plugins/PluginConstants.h"
#include "Service/MasterServiceImpl.h"
#include "Log/Log.h"
#include "PluginManager/PluginRegService.h"
#include "WorkerComponent.h"

namespace dcp {

StandaloneApp::StandaloneApp(const Options& options) : m_options(options) {}

StandaloneApp::~StandaloneApp()
{
    Stop();
}

bool StandaloneApp::InitMasterAndWorker()
{
    m_masterService = std::make_unique<MasterServiceImpl>();
    m_workerComponent = std::make_shared<WorkerComponent>();

    // ZIP 插件元数据（plugin_id/catalog）由 model_manager 进程运行时自注册上报，
    // PluginMetaStore 在收到 RegisterModel RPC 时填充；框架侧不再启动期预注册。

    // 注入执行器：WorkerComponent 同时实现 JobExecutor 接口，直接上转型共享所有权
    // （shared_ptr<WorkerComponent> → shared_ptr<JobExecutor>）。JobDispatcher 与
    // StandaloneApp 各持一份引用，关停时 WorkerComponent 存活至在飞 bthread 排空。
    m_masterService->SetExecutor(m_workerComponent);

    // 初始化 MasterService（本地模式不写 workers.list）
    MasterInitConfig initCfg;
    initCfg.workersList = "";
    initCfg.maxCompletedJobs = m_options.maxCompletedJobs;
    if (!m_masterService->Init(initCfg)) {
        ERRLOG("failed to initialize master service");
        return false;
    }

    return true;
}

bool StandaloneApp::InitServer()
{
    m_server = std::make_unique<brpc::Server>();

    // allow_http_body_to_pb = false：与 MasterApp 保持一致，由 MasterServiceImpl 手动解析 HTTP body
    brpc::ServiceOptions svcOpts;
    svcOpts.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    svcOpts.restful_mappings = kRestfulMapping;
    svcOpts.allow_http_body_to_pb = false;
    if (m_server->AddService(m_masterService.get(), svcOpts) != 0) {
        ERRLOG("failed to add master service");
        return false;
    }

    if (m_server->AddService(m_workerComponent->GetRegService(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("failed to add plugin registration service");
        return false;
    }

    brpc::ServerOptions opts;
    opts.idle_timeout_sec = -1;

    if (m_server->Start(m_options.port, &opts) != 0) {
        ERRLOG("failed to start server on port %d", m_options.port);
        return false;
    }

    m_started = true;
    return true;
}

void StandaloneApp::LogStartupInfo()
{
    auto models = m_workerComponent->ListPlugins();
    if (models.empty()) {
        INFOLOG("Started on port %d, worker reg service ready on same port, no plugin registered yet", m_options.port);
    } else {
        std::ostringstream modelStream;
        for (const auto& model : models) {
            modelStream << model << " ";
        }
        INFOLOG("Started on port %d, registered models: %s", m_options.port, modelStream.str().c_str());
    }
    INFOLOG("Worker plugin reg service ready — containers can register via RegisterModel RPC");
}

bool StandaloneApp::Start()
{
    if (m_started) {
        return true;  // 幂等
    }

    if (!InitMasterAndWorker()) {
        return false;
    }

    // 初始化 SQLite 插件元数据存储（GetPluginsInfo 的数据源）。
    // 放在 InitServer 之前确保插件注册时即可持久化到 SQLite。
    // 失败不阻止启动：插件注册与执行仍可用，仅 ListModels/GetPluginsInfo 返回空。
    if (!m_workerComponent->InitDatabase(m_options.pluginDatabasePath)) {
        ERRLOG("failed to initialize SQLite plugin metadata store");
    }

    // 装配持久化回调：RegisterModel 成功后写入 SQLite（与分布式 WorkerApp::Start() 一致）
    m_workerComponent->GetRegService()->SetPersistCallback(
        [this](const std::string& pluginId, int port, const std::string& version, int catalogId,
               const std::string& modelInfo, const std::vector<std::string>& algorithms, const std::string& type) {
            m_workerComponent->SavePlugin(pluginId, port, version, catalogId, modelInfo, algorithms, type);
        });

    // 装配移除回调：UnregisterModel / 驱逐时删除 SQLite 记录
    m_workerComponent->GetRegService()->SetRemoveCallback(
        [this](const std::string& pluginId) { m_workerComponent->DeletePlugin(pluginId); });
    m_workerComponent->GetRegService()->SetAllowedEndpointHosts(m_options.allowedPluginEndpointHosts);
    m_workerComponent->GetRegService()->SetRegistrationSecret(m_options.pluginRegistrationSecret);

    // 启动健康探测：清理崩溃且永不重注册的插件残留路由（层 3）
    m_workerComponent->StartHealthProbe();

    if (!InitServer()) {
        return false;
    }

    LogStartupInfo();

    return true;
}

void StandaloneApp::RunUntilAskedToQuit()
{
    if (m_server) {
        m_server->RunUntilAskedToQuit();
    }
}

void StandaloneApp::Stop()
{
    if (!m_started) {
        return;
    }
    // 步骤 1：先停 RPC Server，不再接收新请求
    if (m_server) {
        m_server->Stop(0);
        m_server->Join();
        m_server.reset();
    }
    // 步骤 2：清空 WorkerComponent 路由表与 Channel 池，并释放本端引用。
    // 注：reset 仅将引用计数从 2 降到 1（JobDispatcher 仍持一份），WorkerComponent
    // 不会在此析构，而是存活到步骤 3 中 ~JobDispatcher 排空在飞 bthread 之后，
    // 从而避免 bthread 访问已析构对象的悬垂指针。
    if (m_workerComponent) {
        m_workerComponent->StopAll();
        m_workerComponent.reset();
    }
    // 步骤 3：销毁 MasterServiceImpl，等待所有进行中 bthread 结束
    if (m_masterService) {
        m_masterService.reset();
    }
    m_started = false;
    INFOLOG("Standalone stopped");
}

void StandaloneApp::QueryJob(const std::string& jobId, dcp::v1::QueryJobResponse* response)
{
    if (m_masterService) {
        m_masterService->QueryJob(jobId, response);
    }
}

MasterServiceImpl* StandaloneApp::GetMasterService()
{
    return m_masterService.get();
}

}  // namespace dcp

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
#include "plugin/PluginConstants.h"
#include "plugin/PluginUtils.h"
#include "service/MasterServiceImpl.h"
#include "utils/log.h"
#include "PluginRegService.h"
#include "WorkerComponent.h"

namespace dcp {

// kRestfulMapping 定义在 MasterServiceImpl.cpp 中，通过 MasterServiceImpl.h 共享

StandaloneApp::StandaloneApp(const Options& options) : m_options(options) {}

StandaloneApp::~StandaloneApp()
{
    Stop();
}

bool StandaloneApp::PreparePluginMetadata()
{
    // 扫描 ZIP 插件包，解压到 pluginDir（幂等：已解压则跳过）
    ExtractPluginZipsForStartup("Standalone");
    return true;
}

bool StandaloneApp::InitMasterAndWorker()
{
    m_masterService = std::make_unique<MasterServiceImpl>();
    m_workerComponent = std::make_shared<WorkerComponent>();

    // 扫描 plugin_zips/ 预注册元数据（PluginHost 注册时更新 id + modelInfoJson）
    // catalog id 由 PluginHost 启动时本地匹配并通过 RegisterModelRequest.id 上报，
    // Worker 侧不再需要 BenchmarkCatalog 匹配逻辑。
    std::vector<PluginZipMeta> zipMetas;
    ScanPluginZipsMetadata(&zipMetas);
    auto* metaStore = m_workerComponent->GetMetaStore();
    if (metaStore) {
        for (const auto& meta : zipMetas) {
            metaStore->Register(meta.pluginId, /*id*/ -1, meta.modelInfoJson);
        }
        INFOLOG("Standalone: scanned %zu plugin zip(s) for metadata", zipMetas.size());
    }

    // 注入执行器：WorkerComponent 同时实现 JobExecutor 接口，直接上转型共享所有权
    // （shared_ptr<WorkerComponent> → shared_ptr<JobExecutor>）。JobDispatcher 与
    // StandaloneApp 各持一份引用，关停时 WorkerComponent 存活至在飞 bthread 排空。
    m_masterService->SetExecutor(m_workerComponent);

    // 初始化 MasterService（本地模式不写 workers.list）
    MasterInitConfig initCfg;
    initCfg.workersList = "";
    initCfg.maxCompletedJobs = m_options.maxCompletedJobs;
    if (!m_masterService->Init(initCfg)) {
        ERRLOG("Standalone: failed to initialize master service");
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
        ERRLOG("Standalone: failed to add master service");
        return false;
    }

    if (m_server->AddService(m_workerComponent->GetRegService(),
                             brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("Standalone: failed to add plugin registration service");
        return false;
    }

    brpc::ServerOptions opts;
    opts.idle_timeout_sec = -1;

    if (m_server->Start(m_options.port, &opts) != 0) {
        ERRLOG("Standalone: failed to start server on port %d", m_options.port);
        return false;
    }

    m_started = true;
    return true;
}

void StandaloneApp::LogStartupInfo()
{
    auto models = m_workerComponent->ListModels();
    if (models.empty()) {
        INFOLOG("Standalone started on port %d, worker reg service ready on same port, "
                "no plugin registered yet",
                m_options.port);
    } else {
        std::ostringstream modelStream;
        for (const auto& model : models) {
            modelStream << model << " ";
        }
        INFOLOG("Standalone started on port %d, registered models: %s",
                m_options.port, modelStream.str().c_str());
    }
    INFOLOG("Worker plugin reg service ready — containers can register via RegisterModel RPC");
}

bool StandaloneApp::Start()
{
    if (m_started) {
        return true;  // 幂等
    }

    if (!PreparePluginMetadata()) {
        return false;
    }
    if (!InitMasterAndWorker()) {
        return false;
    }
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

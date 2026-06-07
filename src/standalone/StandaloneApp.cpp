/**
 * @file StandaloneApp.cpp
 * @brief 单机模式应用实现（统一架构）
 *
 * 复用 MasterServiceImpl，通过注入 LocalJobExecutor 实现本地执行。
 */

#include "StandaloneApp.h"

#include <filesystem>
#include <sstream>

#include <brpc/server.h>

#include "plugin/BenchmarkCatalog.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginUtils.h"
#include "plugin/PluginWatcher.h"
#include "plugin/runtime/PluginRuntimeDylib.h"
#include "executor/LocalJobExecutor.h"
#include "service/MasterServiceImpl.h"
#include "utils/log.h"
#include "PluginRegService.h"
#include "WorkerComponent.h"
#include "WorkerComponentExecutor.h"

namespace dcp {

// kRestfulMapping 定义在 MasterServiceImpl.cpp 中，通过 MasterServiceImpl.h 共享

StandaloneApp::StandaloneApp(const Options& options) : m_options(options) {}

StandaloneApp::~StandaloneApp()
{
    Stop();
}

bool StandaloneApp::InitPluginRuntime()
{
    m_runtime = std::make_unique<PluginRuntimeDylib>();

    // 扫描 ZIP 插件包，解压到 pluginDir（幂等：已解压则跳过）
    ExtractPluginZipsForStartup("Standalone");

    // 加载插件目录（非致命：目录不存在或为空时进程仍启动）
    if (std::filesystem::exists(kPluginDir)) {
        if (!m_runtime->LoadFromDirectory(kPluginDir)) {
            WARNLOG("Standalone: LoadFromDirectory('%s') returned false, no plugins loaded", kPluginDir);
        }
    } else {
        INFOLOG("Standalone: plugin directory '%s' not found, starting with zero plugins", kPluginDir);
    }

    return true;  // 插件加载失败不阻止启动
}

bool StandaloneApp::InitMasterAndWorker()
{
    m_masterService = std::make_unique<MasterServiceImpl>();
    m_workerComponent = std::make_unique<WorkerComponent>();

    // 扫描 plugin_zips/ 预注册元数据（PluginHost 注册时更新 modelInfoJson）
    std::vector<PluginZipMeta> zipMetas;
    ScanPluginZipsMetadata(&zipMetas);
    auto* metaStore = m_workerComponent->GetMetaStore();
    if (metaStore) {
        for (const auto& meta : zipMetas) {
            metaStore->Register(meta.pluginId, /*id*/ -1, meta.modelInfoJson);
        }
        INFOLOG("Standalone: scanned %zu plugin zip(s) for metadata", zipMetas.size());
    }

    // 扫描 plugin_zips/*.json catalog 并通过 6 字段匹配关联 catalog id
    std::vector<BenchmarkCatalog> catalogs;
    std::error_code ec;
    if (std::filesystem::exists(kPluginZipDir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(kPluginZipDir, ec)) {
            if (ec) break;
            if (!entry.is_regular_file(ec)) continue;
            if (entry.path().extension() != ".json") continue;

            BenchmarkCatalog catalog;
            if (!ParseBenchmarkCatalog(entry.path().string(), &catalog)) {
                WARNLOG("Standalone: failed to parse catalog %s", entry.path().c_str());
                continue;
            }

            std::unordered_map<std::string, int> pluginIdToId;
            ResolveBenchmarkModels(catalog, zipMetas, &pluginIdToId);

            if (metaStore) {
                for (const auto& [pId, cId] : pluginIdToId) {
                    for (const auto& meta : zipMetas) {
                        if (meta.pluginId == pId) {
                            metaStore->Register(pId, cId, meta.modelInfoJson);
                            break;
                        }
                    }
                }
            }

            INFOLOG("Standalone: catalog %s loaded, %zu/%zu models resolved",
                    catalog.sourceFile.c_str(), pluginIdToId.size(), catalog.models.size());
            catalogs.push_back(std::move(catalog));
        }
    }
    m_workerComponent->SetBenchmarkCatalogs(std::move(catalogs));

    // 注入执行器（WorkerComponent 路由模型容器请求）
    auto executor = std::make_unique<WorkerComponentExecutor>(m_workerComponent.get());
    m_masterService->SetExecutor(std::move(executor));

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

    if (m_server->AddService(m_masterService.get(), brpc::SERVER_DOESNT_OWN_SERVICE,
                             kRestfulMapping, true) != 0) {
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

void StandaloneApp::InitPluginWatcher()
{
    m_pluginWatcher = std::make_unique<PluginWatcher>();
    m_pluginWatcher->Start(
        /*onAdd*/
        [this](const std::string& extractedDir) {
            PluginInfo loadedInfo;
            if (m_runtime->LoadPlugin(extractedDir, &loadedInfo)) {
                INFOLOG("PluginWatcher: hot-add success, plugin=%s algos=%zu",
                        loadedInfo.pluginId.c_str(), loadedInfo.algorithms.size());
                std::string dirName = std::filesystem::path(extractedDir).filename().string();
                if (m_pluginWatcher) {
                    m_pluginWatcher->UpdatePluginId(dirName, loadedInfo.pluginId);
                }
            } else {
                WARNLOG("PluginWatcher: hot-add failed for %s", extractedDir.c_str());
            }
        },
        /*onRemove*/
        [this](const std::string& name) {
            if (m_runtime->UnloadPlugin(name)) {
                INFOLOG("PluginWatcher: hot-remove success, plugin=%s", name.c_str());
            } else {
                WARNLOG("PluginWatcher: hot-remove failed for %s", name.c_str());
            }
        });
}

void StandaloneApp::LogStartupInfo()
{
    auto algorithms = m_runtime->ListAlgorithms();
    if (algorithms.empty()) {
        INFOLOG("Standalone started on port %d (local dlopen mode), "
                "worker reg service ready on same port, no local plugins loaded",
                m_options.port);
    } else {
        std::ostringstream algStream;
        for (const auto& alg : algorithms) {
            algStream << alg << " ";
        }
        INFOLOG("Standalone started on port %d, Algorithms: %s",
                m_options.port, algStream.str().c_str());
    }
    INFOLOG("Worker plugin reg service ready — containers can register via RegisterModel RPC");
}

bool StandaloneApp::Start()
{
    if (m_started) {
        return true;  // 幂等
    }

    if (!InitPluginRuntime()) {
        return false;
    }
    if (!InitMasterAndWorker()) {
        return false;
    }
    if (!InitServer()) {
        return false;
    }

    InitPluginWatcher();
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
    // 步骤 2：停止文件监控（先于 PluginRuntime 销毁，避免回调 use-after-free）
    if (m_pluginWatcher) {
        m_pluginWatcher->Stop();
        m_pluginWatcher.reset();
    }
    // 步骤 3：销毁 WorkerComponent（先于 MasterServiceImpl，因为 WorkerComponent 无跨组件依赖）
    if (m_workerComponent) {
        m_workerComponent.reset();
    }
    // 步骤 4：销毁 MasterServiceImpl，等待所有进行中 bthread 结束
    if (m_masterService) {
        m_masterService.reset();
    }
    // 步骤 5：最后销毁 PluginRuntime（此时 bthread 已全部结束，无 use-after-free 风险）
    if (m_runtime) {
        m_runtime->StopAll();
        m_runtime.reset();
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

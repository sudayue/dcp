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

#include "plugin/PluginUtils.h"
#include "plugin/PluginWatcher.h"
#include "plugin/runtime/PluginRuntimeDylib.h"
#include "executor/LocalJobExecutor.h"
#include "service/MasterServiceImpl.h"
#include "utils/log.h"

namespace dcp {

// kRestfulMapping 定义在 MasterServiceImpl.cpp 中，通过 MasterServiceImpl.h 共享

StandaloneApp::StandaloneApp(const Options& options)
    : m_options(options) {}

StandaloneApp::~StandaloneApp() {
    Stop();
}

bool StandaloneApp::Start() {
    if (m_started) {
        return true;  // 幂等
    }

    // 创建 dlopen 插件运行时
    m_runtime = std::make_unique<PluginRuntimeDylib>();

    // 扫描 ZIP 插件包，解压到 pluginDir（幂等：已解压则跳过）
    {
        std::vector<std::string> zipErrors;
        auto extracted = ExtractPluginZipsFromDirectory(
            m_options.pluginZipDir, m_options.pluginDir,
            m_options.genericPluginPath, &zipErrors);
        for (const auto& err : zipErrors) {
            WARNLOG("Standalone: plugin zip extraction failed: %s", err.c_str());
        }
        if (!extracted.empty()) {
            INFOLOG("Standalone: extracted %zu plugin zip(s) from %s to %s",
                    extracted.size(), m_options.pluginZipDir.c_str(),
                    m_options.pluginDir.c_str());
        }
    }

    // 加载插件目录（非致命：目录不存在或为空时进程仍启动）
    // 构建时配置的插件和运行时加载的插件统一在此目录下管理
    if (std::filesystem::exists(m_options.pluginDir)) {
        m_runtime->LoadFromDirectory(m_options.pluginDir);
    } else {
        INFOLOG("Standalone: plugin directory '%s' not found, starting with zero plugins",
                m_options.pluginDir.c_str());
    }

    // 创建 MasterServiceImpl
    m_masterService = std::make_unique<MasterServiceImpl>();

    // 创建并注入本地执行器
    auto executor = std::make_unique<LocalJobExecutor>(m_runtime.get());
    m_masterService->SetExecutor(std::move(executor));

    // 设置插件管理相关（运行时加载的 zip 解压到 pluginDir 下）
    m_masterService->SetPluginRuntime(m_runtime.get());
    m_masterService->SetPluginPaths(m_options.genericPluginPath,
                                     m_options.pluginDir);

    // 初始化（本地模式下传空路径，不需要 workers.list）
    if (!m_masterService->Init("")) {
        ERRLOG("Standalone: failed to initialize master service");
        return false;
    }

    // 应用 maxCompletedJobs 配置（覆盖 Init 从 gflag 设置的默认值）
    m_masterService->SetMaxCompletedJobs(static_cast<size_t>(m_options.maxCompletedJobs));

    // 创建并启动 HTTP Server
    m_server = std::make_unique<brpc::Server>();

    if (m_server->AddService(m_masterService.get(), brpc::SERVER_DOESNT_OWN_SERVICE,
                             kRestfulMapping, true) != 0) {
        ERRLOG("Standalone: failed to add service");
        return false;
    }

    brpc::ServerOptions opts;
    opts.idle_timeout_sec = -1;

    if (m_server->Start(m_options.port, &opts) != 0) {
        ERRLOG("Standalone: failed to start server on port %d", m_options.port);
        return false;
    }

    m_started = true;

    // 启动插件目录热加载监控
    m_pluginWatcher = std::make_unique<PluginWatcher>();
    m_pluginWatcher->Start(
        m_options.pluginZipDir,
        m_options.pluginDir,
        m_options.genericPluginPath,
        /*onAdd*/ [this](const std::string& extractedDir) {
            PluginInfo loadedInfo;
            if (m_runtime->LoadPlugin(extractedDir, &loadedInfo)) {
                INFOLOG("PluginWatcher: hot-add success, plugin=%s algos=%zu",
                        loadedInfo.pluginId.c_str(), loadedInfo.algorithms.size());
                // 缓存映射以备后续删除
                std::string dirName = std::filesystem::path(extractedDir).filename().string();
                if (m_pluginWatcher) {
                    m_pluginWatcher->UpdatePluginId(dirName, loadedInfo.pluginId);
                }
            } else {
                WARNLOG("PluginWatcher: hot-add failed for %s", extractedDir.c_str());
            }
        },
        /*onRemove*/ [this](const std::string& name) {
            if (m_runtime->UnloadPlugin(name)) {
                INFOLOG("PluginWatcher: hot-remove success, plugin=%s", name.c_str());
            } else {
                WARNLOG("PluginWatcher: hot-remove failed for %s", name.c_str());
            }
        });

    auto algorithms = m_runtime->ListAlgorithms();
    if (algorithms.empty()) {
        INFOLOG("Standalone started on port %d, no plugins loaded (ready for runtime loading)",
                m_options.port);
    } else {
        std::ostringstream algStream;
        for (const auto& alg : algorithms) {
            algStream << alg << " ";
        }
        INFOLOG("Standalone started on port %d, Algorithms: %s", m_options.port, algStream.str().c_str());
    }

    return true;
}

void StandaloneApp::RunUntilAskedToQuit() {
    if (m_server) {
        m_server->RunUntilAskedToQuit();
    }
}

void StandaloneApp::Stop() {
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
    // 步骤 3：销毁 MasterServiceImpl，等待所有进行中 bthread 结束
    if (m_masterService) {
        m_masterService.reset();
    }
    // 步骤 4：最后销毁 PluginRuntime（此时 bthread 已全部结束，无 use-after-free 风险）
    if (m_runtime) {
        m_runtime->StopAll();
        m_runtime.reset();
    }
    m_started = false;
    INFOLOG("Standalone stopped");
}

void StandaloneApp::QueryJob(const std::string& jobId,
                             dcp::v1::QueryJobResponse* response) {
    if (m_masterService) {
        m_masterService->QueryJob(jobId, response);
    }
}

MasterServiceImpl* StandaloneApp::GetMasterService() {
    return m_masterService.get();
}

}  // namespace dcp

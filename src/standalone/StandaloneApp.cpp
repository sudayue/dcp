/**
 * @file StandaloneApp.cpp
 * @brief 单机模式应用实现（统一架构）
 *
 * 复用 MasterServiceImpl，通过注入 LocalJobExecutor 实现本地执行。
 */

#include "StandaloneApp.h"

#include <sstream>

#include <brpc/server.h>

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
    if (!m_runtime->LoadFromDirectory(m_options.pluginDir)) {
        ERRLOG("Standalone: no plugin libraries loaded from %s", m_options.pluginDir.c_str());
        return false;
    }

    // 创建 MasterServiceImpl
    m_masterService = std::make_unique<MasterServiceImpl>();

    // 创建并注入本地执行器
    auto executor = std::make_unique<LocalJobExecutor>(m_runtime.get());
    m_masterService->SetExecutor(std::move(executor));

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

    std::ostringstream algStream;
    for (const auto& alg : m_runtime->ListAlgorithms()) {
        algStream << alg << " ";
    }
    INFOLOG("Standalone started on port %d, Algorithms: %s", m_options.port, algStream.str().c_str());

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
    // 步骤 2：销毁 MasterServiceImpl，等待所有进行中 bthread 结束
    if (m_masterService) {
        m_masterService.reset();
    }
    // 步骤 3：最后销毁 PluginRuntime（此时 bthread 已全部结束，无 use-after-free 风险）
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

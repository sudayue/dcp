/**
 * @file StandaloneApp.cpp
 * @brief 单机模式应用实现（统一架构）
 *
 * 复用 MasterServiceImpl，通过注入 LocalJobExecutor 实现本地执行。
 */

#include "StandaloneApp.h"

#include "plugin/PluginRuntimeInProcess.h"
#include "executor/LocalJobExecutor.h"
#include "service/MasterServiceImpl.h"

#include <brpc/server.h>
#include <iostream>

namespace dcp {

/**
 * @brief RESTful 路由映射表
 *
 * 定义 HTTP 路径到内部服务方法的映射关系。
 * 与 MasterApp 保持一致的路由规则。
 */
static const char* kRestfulMapping =
    "/api/v1/jobs/calculate => Calculate, "
    "/api/v1/jobs/submit => SubmitJob, "
    "/api/v1/jobs/status => QueryJob, "
    "/api/v1/algorithms => ListAlgorithms, "
    "/api/v1/maintenance/cleanup => CleanupResults";

StandaloneApp::StandaloneApp(const Options& options)
    : m_options(options) {}

StandaloneApp::~StandaloneApp() {
    Stop();
}

bool StandaloneApp::Start() {
    if (m_started) {
        return true;  // 幂等
    }

    // 创建进程内算法运行时
    m_runtime = std::make_unique<PluginRuntimeInProcess>();
    if (!m_runtime->LoadFromDirectory("")) {
        std::cerr << "[DCP] Standalone: no algorithms registered" << std::endl;
        return false;
    }

    // 创建 MasterServiceImpl
    m_masterService = std::make_unique<MasterServiceImpl>();

    // 设置输出目录
    m_masterService->SetOutputDir(m_options.outputDir);

    // 创建并注入本地执行器
    auto executor = std::make_unique<LocalJobExecutor>(m_runtime.get());
    m_masterService->SetExecutor(std::move(executor));

    // 初始化（本地模式下传空路径，不需要 workers.list）
    if (!m_masterService->Init("")) {
        std::cerr << "[DCP] Standalone: failed to initialize master service" << std::endl;
        return false;
    }

    // 创建并启动 HTTP Server
    m_server = std::make_unique<brpc::Server>();

    if (m_server->AddService(m_masterService.get(), brpc::SERVER_DOESNT_OWN_SERVICE,
                             kRestfulMapping, true) != 0) {
        std::cerr << "[DCP] Standalone: failed to add service" << std::endl;
        return false;
    }

    brpc::ServerOptions opts;
    opts.idle_timeout_sec = -1;

    if (m_server->Start(m_options.port, &opts) != 0) {
        std::cerr << "[DCP] Standalone: failed to start server on port "
                  << m_options.port << std::endl;
        return false;
    }

    m_started = true;

    std::cout << "[DCP] Standalone started on port " << m_options.port << std::endl;
    std::cout << "[DCP] Algorithms: ";
    for (const auto& alg : m_runtime->ListAlgorithms()) {
        std::cout << alg << " ";
    }
    std::cout << std::endl;

    return true;
}

void StandaloneApp::RunUntilAskedToQuit() {
    if (m_server) {
        m_server->RunUntilAskedToQuit();
    }
}

void StandaloneApp::Stop() {
    if (m_runtime) {
        m_runtime->StopAll();
        m_runtime.reset();
    }
    if (m_masterService) {
        m_masterService.reset();
    }
    if (m_server) {
        m_server->Stop(0);
        m_server.reset();
    }
    m_started = false;
    std::cout << "[DCP] Standalone stopped" << std::endl;
}

MasterServiceImpl* StandaloneApp::GetMasterService() {
    return m_masterService.get();
}

}  // namespace dcp

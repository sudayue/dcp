/**
 * @file ManagerApp.cpp
 * @brief Manager 进程生命周期实现
 *
 * 负责 Manager 进程的启动、运行和停止，配置 HTTP/RPC 服务与 RESTful 路由映射。
 */

#include "ManagerApp.h"

namespace dcp {

static const char* kRestfulMapping =
    "/api/v1/jobs/bellhop-tl => SubmitJob, "
    "/api/v1/jobs/* => QueryJob, "
    "/api/v1/jobs/cancel => CancelJob, "
    "/api/v1/maintenance/cleanup => CleanupResults";

ManagerApp::ManagerApp(const std::string& listenAddress)
    : m_started(false),
      m_listenAddress(ResolveListenAddress(listenAddress)),
      m_managerService(std::make_unique<ManagerService>()),
      m_managerHttpService(nullptr, "./outputs", 24),
      m_schedulerService(nullptr),
      m_server() {
    m_managerHttpService.SetManagerService(m_managerService.get());
    m_schedulerService.SetManagerService(m_managerService.get());
}

ManagerApp::ManagerApp(const Options& options)
    : m_started(false),
      m_listenAddress(ResolveListenAddress(options.listenAddress)),
      m_managerService(),
      m_managerHttpService(nullptr, options.outputDir, options.retentionHours),
      m_schedulerService(nullptr),
      m_server() {
    ManagerService::Options serviceOptions;
    serviceOptions.storeType = options.storeType;
    serviceOptions.dbPath = options.dbPath;
    m_managerService = std::make_unique<ManagerService>(serviceOptions, std::function<uint64_t()>());
    m_managerHttpService.SetManagerService(m_managerService.get());
    m_schedulerService.SetManagerService(m_managerService.get());
}

ManagerApp::~ManagerApp() {
    Stop();
}

std::string ManagerApp::Start() {
    if (m_started) {
        return "OK";
    }

    if (m_server.AddService(
            &m_managerHttpService,
            brpc::SERVER_DOESNT_OWN_SERVICE,
            kRestfulMapping,
            true) != 0) {
        return "ADD_SERVICE_FAILED";
    }

    if (m_server.AddService(&m_schedulerService, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        return "ADD_SCHEDULER_SERVICE_FAILED";
    }

    brpc::ServerOptions options;
    if (m_server.Start(m_listenAddress.c_str(), &options) != 0) {
        return "START_SERVER_FAILED";
    }

    m_started = true;
    return "OK";
}

void ManagerApp::RunUntilAskedToQuit() {
    if (!m_started) return;
    m_server.RunUntilAskedToQuit();
}

void ManagerApp::Stop() {
    if (!m_started) return;
    m_server.Stop(0);
    m_server.Join();
    m_started = false;
}

std::string ManagerApp::ListenAddress() const {
    return m_listenAddress;
}

std::string ManagerApp::ResolveListenAddress(const std::string& listenAddress) const {
    if (!listenAddress.empty()) {
        return listenAddress;
    }
    return "0.0.0.0:8710";
}

}  // namespace dcp

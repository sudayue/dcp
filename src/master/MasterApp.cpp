/**
 * @file MasterApp.cpp
 * @brief Master 进程生命周期实现
 *
 * 负责 Master 进程的启动、运行和停止，配置独立南北向服务。
 *
 * @section master_app_impl_flow 启动流程
 *
 * 1. 构造 MasterApp：保存配置
 * 2. Start()：创建组件、注册服务，设置 RESTful 路由，启动服务器
 * 3. RunUntilAskedToQuit()：阻塞等待退出信号
 * 4. Stop()：优雅停止服务器
 *
 * @see MasterApp.h
 * @see dcp::HttpGateway
 * @see dcp::WorkerReportRpc
 */

#include "MasterApp.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>

#include <unistd.h>

#include "Config/YamlReader.h"
#include "Job/JobService.h"
#include "Log/Log.h"

namespace dcp {

MasterApp::MasterApp(const MasterAppOptions& opts) : m_opts(opts) {}

MasterApp::~MasterApp()
{
    Stop();
}

bool MasterApp::Start()
{
    if (m_started) {
        return true;
    }

    if (!m_componentsInitialized) {
        m_runtimeDb = std::make_unique<RuntimeDb>(m_opts.masterConfig.runtimeDb);
        m_runtimeDb->Initialize(static_cast<int>(getpid()));
        m_jobRegistry = std::make_unique<JobRegistry>(m_opts.masterConfig.jobRegistry);
        m_workerService = std::make_unique<WorkerService>(m_opts.masterConfig.workerService, *m_jobRegistry,
                                                          *m_runtimeDb);
        m_taskClient = std::make_unique<WorkerTaskClient>(m_opts.masterConfig.channel);
        m_jobService = std::make_unique<JobService>(*m_jobRegistry, *m_workerService, *m_taskClient);
        m_httpGateway = std::make_unique<HttpGateway>(*m_workerService, *m_taskClient, *m_jobService);
        m_workerReportRpc = std::make_unique<WorkerReportRpc>(*m_workerService, *m_jobRegistry);
        m_componentsInitialized = true;
    }

    const auto resetServers = [this]() {
        m_httpServer = std::make_unique<brpc::Server>();
        m_workerControlServer = std::make_unique<brpc::Server>();
    };

    // 注册北向 HTTP 服务。
    // allow_http_body_to_pb = false：禁用自动 json2pb，HTTP body 保留在 attachment 中，
    // 由 HttpGateway 按新旧 HTTP 路由解析，内部作业链路只接收不透明 JSON 文本。
    brpc::ServiceOptions svcOpts;
    svcOpts.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    svcOpts.restful_mappings = kMasterRestfulMapping;
    svcOpts.allow_http_body_to_pb = false;
    if (m_httpServer->AddService(m_httpGateway.get(), svcOpts) != 0) {
        ERRLOG("北向 HTTP 服务注册失败");
        resetServers();
        return false;
    }

    brpc::ServiceOptions workerControlServiceOptions;
    workerControlServiceOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    if (m_workerControlServer->AddService(m_workerReportRpc.get(), workerControlServiceOptions) != 0) {
        ERRLOG("Worker 控制服务注册失败");
        resetServers();
        return false;
    }

    // 配置服务器选项
    brpc::ServerOptions options;
    options.idle_timeout_sec = 60;  // 空闲连接超时 60 秒

    if (m_workerControlServer->Start(m_opts.workerControlPort, &options) != 0) {
        ERRLOG("Worker 控制服务启动失败，端口可能被占用：%d", m_opts.workerControlPort);
        resetServers();
        return false;
    }

    if (m_httpServer->Start(m_opts.port, &options) != 0) {
        ERRLOG("北向 HTTP 服务启动失败，端口可能被占用：%d", m_opts.port);
        m_workerControlServer->Stop(0);
        m_workerControlServer->Join();
        resetServers();
        return false;
    }

    if (!m_workerService->Start()) {
        ERRLOG("WorkerService 后台过期扫描启动失败");
        m_httpServer->Stop(0);
        m_workerControlServer->Stop(0);
        m_httpServer->Join();
        m_workerControlServer->Join();
        resetServers();
        return false;
    }

    if (!m_jobService->Start()) {
        ERRLOG("Job 服务后台扫描启动失败");
        m_workerService->Stop();
        m_httpServer->Stop(0);
        m_workerControlServer->Stop(0);
        m_httpServer->Join();
        m_workerControlServer->Join();
        resetServers();
        return false;
    }
    m_started = true;
    return true;
}

bool MasterApp::IsWorkerRegistered(const std::string& endpoint) const
{
    return m_workerService && m_workerService->HasWorker(endpoint);
}

void MasterApp::RunUntilAskedToQuit()
{
    if (!m_started) {
        return;
    }
    m_httpServer->RunUntilAskedToQuit();
}

void MasterApp::Stop()
{
    if (!m_started.exchange(false)) {
        return;
    }
    m_httpServer->Stop(0);
    m_workerControlServer->Stop(0);
    m_httpServer->Join();
    m_workerControlServer->Join();
    if (m_jobService) {
        m_jobService->Stop();
    }
    if (m_workerService) {
        m_workerService->Stop();
    }
    m_httpGateway.reset();
    m_workerReportRpc.reset();
    m_jobService.reset();
    m_taskClient.reset();
    m_workerService.reset();
    m_jobRegistry.reset();
    if (m_runtimeDb) {
        m_runtimeDb->Close();
        m_runtimeDb.reset();
    }
    m_componentsInitialized = false;
    m_httpServer = std::make_unique<brpc::Server>();
    m_workerControlServer = std::make_unique<brpc::Server>();
}

MasterProcessConfig LoadMasterProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    MasterProcessConfig config;
    auto& appOptions = config.appOptions;
    reader.Fill("master.port", appOptions.port);
    reader.Fill("master.worker_control_port", appOptions.workerControlPort);
    reader.Fill("master.channel.connect_timeout_ms", appOptions.masterConfig.channel.connectTimeoutMs);
    reader.Fill("master.channel.timeout_ms", appOptions.masterConfig.channel.timeoutMs);
    reader.Fill("master.channel.max_retry", appOptions.masterConfig.channel.maxRetry);
    std::int64_t snapshotTtlMs = appOptions.masterConfig.workerService.snapshotTtl.count();
    std::int64_t firstSnapshotGracePeriodMs = appOptions.masterConfig.workerService.firstSnapshotGracePeriod.count();
    std::int64_t terminalRetentionMs = appOptions.masterConfig.jobRegistry.terminalRetention.count();
    reader.Fill("master.worker_directory.snapshot_ttl_ms", snapshotTtlMs);
    reader.Fill("master.worker_directory.first_snapshot_grace_period_ms", firstSnapshotGracePeriodMs);
    reader.Fill("master.job_registry.terminal_retention_ms", terminalRetentionMs);
    reader.Fill("master.job_registry.max_terminal_jobs", appOptions.masterConfig.jobRegistry.maxTerminalJobs);
    reader.Fill("master.job_registry.max_result_bytes_per_job",
                appOptions.masterConfig.jobRegistry.maxResultBytesPerJob);
    reader.Fill("master.job_registry.max_total_result_bytes", appOptions.masterConfig.jobRegistry.maxTotalResultBytes);
    reader.Fill("master.job_registry.cleanup_batch_size", appOptions.masterConfig.jobRegistry.cleanupBatchSize);
    std::string runtimeDbPath;
    reader.Fill("master.runtime_db.path", runtimeDbPath);
    if (!runtimeDbPath.empty()) {
        appOptions.masterConfig.runtimeDb.dbPath = runtimeDbPath;
    }
    config.logging = log::LoadLogConfig(reader);

    if (appOptions.port <= 0 || appOptions.port > 65535 || appOptions.workerControlPort <= 0 ||
        appOptions.workerControlPort > 65535 || appOptions.masterConfig.channel.connectTimeoutMs <= 0 ||
        appOptions.masterConfig.channel.timeoutMs <= 0 || appOptions.masterConfig.channel.maxRetry < 0 ||
        snapshotTtlMs <= 0 || firstSnapshotGracePeriodMs <= 0 || terminalRetentionMs < 0 ||
        appOptions.masterConfig.jobRegistry.maxTerminalJobs == 0 ||
        appOptions.masterConfig.jobRegistry.maxResultBytesPerJob == 0 ||
        appOptions.masterConfig.jobRegistry.maxTotalResultBytes == 0 ||
        appOptions.masterConfig.jobRegistry.maxResultBytesPerJob >
            appOptions.masterConfig.jobRegistry.maxTotalResultBytes ||
        appOptions.masterConfig.jobRegistry.cleanupBatchSize == 0) {
        throw std::runtime_error("Master 配置值超出允许范围");
    }
    appOptions.masterConfig.workerService.snapshotTtl = std::chrono::milliseconds(snapshotTtlMs);
    appOptions.masterConfig.workerService.firstSnapshotGracePeriod =
        std::chrono::milliseconds(firstSnapshotGracePeriodMs);
    appOptions.masterConfig.jobRegistry.terminalRetention = std::chrono::milliseconds(terminalRetentionMs);
    return config;
}

}  // namespace dcp

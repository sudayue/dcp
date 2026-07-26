/**
 * @file MasterApp.cpp
 * @brief Master 进程生命周期实现
 *
 * 负责 Master 进程的启动、运行和停止，配置独立南北向服务。
 *
 * @section master_app_impl_flow 启动流程
 *
 * 1. 构造 MasterApp：保存配置并创建 WorkerDirectory
 * 2. Start()：注册服务，设置 RESTful 路由，启动服务器
 * 3. RunUntilAskedToQuit()：阻塞等待退出信号
 * 4. Stop()：优雅停止服务器
 *
 * @see MasterApp.h
 * @see dcp::MasterHttpGateway
 * @see dcp::WorkerControlGateway
 */

#include "MasterApp.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <stdexcept>

#include "Config/YamlReader.h"
#include "Job/JobManager.h"
#include "Job/JobRegistry.h"
#include "Log/Log.h"
#include "Worker/WorkerClient.h"
#include "Worker/WorkerDirectory.h"
#include "Worker/WorkerRouter.h"
#include "Worker/WorkerSessionInvalidator.h"

namespace dcp {

/**
 * @brief 构造函数
 */
MasterApp::MasterApp(const MasterAppOptions& opts) : m_opts(opts) {}

/**
 * @brief 析构函数
 *
 * 停止 Master 服务并释放资源。
 *
 * @note 会调用 Stop() 确保服务已停止
 */
MasterApp::~MasterApp()
{
    Stop();
}

/**
 * @brief 启动 Master 服务
 *
 * 初始化作业模块，分别注册并启动北向服务和 Worker 控制服务。
 *
 * 执行流程：
 * 1. 检查是否已启动（幂等）
 * 2. 注册北向 Gateway 与 Worker 控制 Gateway
 * 3. 配置服务器选项（空闲超时等）
 * 4. 启动服务器监听
 *
 * @return true 表示启动成功，false 表示启动失败（服务已启动或初始化错误）
 * @note 如果服务已经启动，此方法会直接返回 true（幂等操作）
 * @note 失败可能原因：端口被占用、服务注册失败等
 */
bool MasterApp::Start()
{
    if (m_started) {
        return true;
    }

    if (!m_componentsInitialized) {
        m_workerDirectory = std::make_unique<WorkerDirectory>(m_opts.masterConfig.workerDirectory);
        m_jobRegistry = std::make_unique<JobRegistry>(m_opts.masterConfig.jobRegistry);
        m_sessionInvalidator = std::make_unique<WorkerSessionInvalidator>(*m_workerDirectory, *m_jobRegistry);
        m_workerChannelPool = std::make_unique<WorkerChannelPool>(
            WorkerChannelOptions{m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.timeoutMs,
                                 m_opts.masterConfig.channel.maxRetry});
        m_workerClient = std::make_unique<WorkerClient>(*m_workerChannelPool);
        m_workerRouter = std::make_unique<WorkerRouter>(*m_workerDirectory, *m_workerClient, *m_sessionInvalidator);
        m_jobManager = std::make_unique<JobManager>(*m_jobRegistry, *m_workerRouter, *m_sessionInvalidator);
        m_httpGateway =
            std::make_unique<MasterHttpGateway>(m_workerRouter.get(), m_jobManager.get(), m_workerDirectory.get());
        m_workerControlGateway = std::make_unique<WorkerControlGateway>(m_workerDirectory.get(), m_jobManager.get(),
                                                                        m_sessionInvalidator.get());
        m_componentsInitialized = true;
    }

    const auto resetServers = [this]() {
        m_httpServer = std::make_unique<brpc::Server>();
        m_workerControlServer = std::make_unique<brpc::Server>();
    };

    // 注册北向 HTTP 服务。
    // allow_http_body_to_pb = false：禁用自动 json2pb，HTTP body 保留在 attachment 中，
    // 由 MasterHttpGateway 按新旧 HTTP 路由解析，内部作业链路只接收不透明 JSON 文本。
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
    if (m_workerControlServer->AddService(m_workerControlGateway.get(), workerControlServiceOptions) != 0) {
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

    if (!m_jobManager->Start()) {
        ERRLOG("Job 管理器后台扫描启动失败");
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
    return m_workerDirectory && m_workerDirectory->HasWorker(endpoint);
}

/**
 * @brief 运行服务直到收到退出信号
 *
 * 阻塞当前线程，持续处理请求直到接收到退出信号（SIGINT/SIGTERM）。
 *
 * @note 必须先调用 Start() 成功后才可调用此方法
 * @see Stop()
 */
void MasterApp::RunUntilAskedToQuit()
{
    if (!m_started) {
        return;
    }
    m_httpServer->RunUntilAskedToQuit();
}

/**
 * @brief 停止 Master 服务
 *
 * 优雅停止 brpc 服务器，等待所有进行中的请求处理完成。
 *
 * 执行流程：
 * 1. 检查是否已启动
 * 2. 调用 Stop(0) 开始停止
 * 3. 调用 Join() 等待所有请求完成
 *
 * @note 多次调用是安全的
 * @see RunUntilAskedToQuit()
 */
void MasterApp::Stop()
{
    if (!m_started.exchange(false)) {
        return;
    }
    m_httpServer->Stop(0);
    m_workerControlServer->Stop(0);
    m_httpServer->Join();
    m_workerControlServer->Join();
    if (m_jobManager) {
        m_jobManager->Stop();
    }
    m_httpGateway.reset();
    m_workerControlGateway.reset();
    m_jobManager.reset();
    m_workerRouter.reset();
    m_workerClient.reset();
    m_workerChannelPool.reset();
    m_sessionInvalidator.reset();
    m_jobRegistry.reset();
    m_workerDirectory.reset();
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
    std::int64_t snapshotTtlMs = appOptions.masterConfig.workerDirectory.snapshotTtl.count();
    std::int64_t firstSnapshotGracePeriodMs = appOptions.masterConfig.workerDirectory.firstSnapshotGracePeriod.count();
    std::int64_t terminalRetentionMs = appOptions.masterConfig.jobRegistry.terminalRetention.count();
    reader.Fill("master.worker_directory.snapshot_ttl_ms", snapshotTtlMs);
    reader.Fill("master.worker_directory.first_snapshot_grace_period_ms", firstSnapshotGracePeriodMs);
    reader.Fill("master.job_registry.terminal_retention_ms", terminalRetentionMs);
    reader.Fill("master.job_registry.max_terminal_jobs", appOptions.masterConfig.jobRegistry.maxTerminalJobs);
    reader.Fill("master.job_registry.max_result_bytes_per_job",
                appOptions.masterConfig.jobRegistry.maxResultBytesPerJob);
    reader.Fill("master.job_registry.max_total_result_bytes", appOptions.masterConfig.jobRegistry.maxTotalResultBytes);
    reader.Fill("master.job_registry.cleanup_batch_size", appOptions.masterConfig.jobRegistry.cleanupBatchSize);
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
    appOptions.masterConfig.workerDirectory.snapshotTtl = std::chrono::milliseconds(snapshotTtlMs);
    appOptions.masterConfig.workerDirectory.firstSnapshotGracePeriod =
        std::chrono::milliseconds(firstSnapshotGracePeriodMs);
    appOptions.masterConfig.jobRegistry.terminalRetention = std::chrono::milliseconds(terminalRetentionMs);
    return config;
}

}  // namespace dcp

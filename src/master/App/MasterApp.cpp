/**
 * @file MasterApp.cpp
 * @brief Master 进程生命周期实现
 */

#include "MasterApp.h"

#include <exception>
#include <memory>
#include <stdexcept>
#include <utility>

#include <unistd.h>

#include "Http/HttpGateway.h"
#include "Http/HttpServer.h"
#include "Job/JobService.h"
#include "Log/Log.h"

namespace dcp {

MasterApp::MasterApp(const MasterAppOptions& opts) : m_opts(opts) {}

MasterApp::~MasterApp()
{
    Stop();
}

void MasterApp::BuildLocked()
{
    m_workerControlServer = std::make_shared<brpc::Server>();
    m_runtimeDb = std::make_unique<RuntimeDb>(m_opts.masterConfig.runtimeDb);
    const auto projectionResult = m_runtimeDb->Initialize(static_cast<int>(getpid()));
    if (projectionResult == RuntimeDbInitResult::kOwnerConflict) {
        throw std::runtime_error("RuntimeDb 已有 owner，拒绝启动第二个 Master");
    }
    if (projectionResult == RuntimeDbInitResult::kProjectionUnavailable) {
        WARNLOG("RuntimeDb 初始化失败，Master 将继续运行但无本机状态投影");
    }
    m_jobRegistry = std::make_unique<JobRegistry>(m_opts.masterConfig.jobRegistry);
    m_workerService = std::make_unique<WorkerService>(m_opts.masterConfig.workerService, *m_runtimeDb);
    m_workerClient = std::make_unique<WorkerClient>(
        WorkerClientOptions{m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.timeoutMs});
    m_probeClient = std::make_unique<WorkerProbeClient>(WorkerProbeClientOptions{
        m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.probeTimeoutMs});

    auto* workerClient = m_workerClient.get();
    JobExecutionPort executionPort;
    executionPort.calculate = [workerClient](const WorkerDispatchTarget& target,
                                             const execution_contract::ExecutionCommand& command) {
        return workerClient->Calculate(target, command);
    };
    m_jobService = std::make_unique<JobService>(*m_jobRegistry, *m_workerService, std::move(executionPort),
                                                m_opts.masterConfig.jobService);
    m_httpGateway = std::make_unique<HttpGateway>(*m_workerService, *m_jobService);
    m_httpServer = std::make_unique<HttpServer>(m_opts.httpWorkerThreads);
    m_httpGateway->RegisterRoutes(*m_httpServer);
    m_masterControlV2Rpc = std::make_unique<MasterControlV2Rpc>(
        *m_workerService, [this](const std::string& endpoint) { return m_probeClient->Probe(endpoint); });
}

bool MasterApp::RegisterLocked()
{
    brpc::ServiceOptions controlOptions;
    controlOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    if (m_workerControlServer->AddService(m_masterControlV2Rpc.get(), controlOptions) != 0) {
        ERRLOG("Worker v2 控制服务注册失败");
        return false;
    }
    return true;
}

bool MasterApp::StartServicesLocked()
{
    if (!m_workerService->Start()) {
        ERRLOG("WorkerService 后台过期扫描启动失败");
        return false;
    }
    if (!m_jobService->Start()) {
        ERRLOG("Job 服务后台扫描启动失败");
        return false;
    }

    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = 60;
    if (m_workerControlServer->Start(m_opts.workerControlPort, &serverOptions) != 0) {
        ERRLOG("Worker 控制服务启动失败，端口可能被占用：%d", m_opts.workerControlPort);
        return false;
    }
    m_workerControlStarted = true;
    if (!m_httpServer->Start(m_opts.port)) {
        ERRLOG("北向 HTTP 服务启动失败，端口可能被占用：%d", m_opts.port);
        return false;
    }
    m_httpStarted = true;
    return true;
}

bool MasterApp::Start()
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    if (m_state == State::kRunning) {
        return true;
    }
    m_state = State::kStarting;

    const auto rollback = [this]() {
        ResetLocked();
        m_state = State::kStopped;
        return false;
    };

    try {
        BuildLocked();
        if (!RegisterLocked() || !StartServicesLocked()) {
            return rollback();
        }
        m_state = State::kRunning;
        if (m_opts.readyOnStart && !SetReadyLocked(true)) {
            WARNLOG("RuntimeDb ready 投影失败，Master 业务服务保持运行");
        }
        return true;
    } catch (const std::exception& error) {
        ERRLOG("Master 启动异常: %s", error.what());
    } catch (...) {
        ERRLOG("Master 启动发生未知异常");
    }
    return rollback();
}

bool MasterApp::SetReadyLocked(bool ready)
{
    if (!m_runtimeDb || !m_runtimeDb->IsAvailable()) {
        return true;
    }
    return m_runtimeDb->SetReady(ready);
}

bool MasterApp::SetReady(bool ready)
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    return SetReadyLocked(ready);
}

bool MasterApp::IsWorkerRegistered(const std::string& endpoint) const
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    return m_workerService && m_workerService->HasWorker(endpoint);
}

void MasterApp::RunUntilAskedToQuit()
{
    // 北向已切换为 cpp-httplib，退出信号（SIGINT/SIGTERM → brpc::AskToQuit）由南向
    // brpc 服务器的 RunUntilAskedToQuit 承载，阻塞语义保持不变。
    std::shared_ptr<brpc::Server> server;
    {
        std::lock_guard<std::mutex> lock(m_lifecycleMutex);
        if (m_state != State::kRunning) {
            return;
        }
        server = m_workerControlServer;
    }
    server->RunUntilAskedToQuit();
}

void MasterApp::ResetLocked()
{
    if (m_runtimeDb && m_runtimeDb->IsAvailable() && !SetReadyLocked(false)) {
        WARNLOG("RuntimeDb ready=0 投影失败");
    }
    if (m_httpStarted && m_httpServer) {
        m_httpServer->Stop();
    }
    if (m_workerControlStarted && m_workerControlServer) {
        m_workerControlServer->Stop(0);
    }
    if (m_httpStarted && m_httpServer) {
        m_httpServer->Join();
    }
    if (m_workerControlStarted && m_workerControlServer) {
        m_workerControlServer->Join();
    }
    m_httpStarted = false;
    m_workerControlStarted = false;

    if (m_jobService) {
        m_jobService->Stop();
    }
    if (m_workerService) {
        m_workerService->Stop();
    }
    m_httpGateway.reset();
    m_masterControlV2Rpc.reset();
    m_jobService.reset();
    m_workerClient.reset();
    m_probeClient.reset();
    m_workerService.reset();
    m_jobRegistry.reset();
    if (m_runtimeDb) {
        m_runtimeDb->Close();
        m_runtimeDb.reset();
    }
    m_httpServer.reset();
    m_workerControlServer.reset();
}

void MasterApp::Stop()
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    if (m_state == State::kStopped) {
        return;
    }
    m_state = State::kStopping;
    ResetLocked();
    m_state = State::kStopped;
}

}  // namespace dcp

/**
 * @file MasterApp.cpp
 * @brief Master 进程生命周期实现
 */

#include "MasterApp.h"

#include <exception>
#include <memory>
#include <utility>

#include <unistd.h>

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
    m_httpServer = std::make_shared<brpc::Server>();
    m_workerControlServer = std::make_shared<brpc::Server>();
    m_runtimeDb = std::make_unique<RuntimeDb>(m_opts.masterConfig.runtimeDb);
    if (!m_runtimeDb->Initialize(static_cast<int>(getpid()))) {
        WARNLOG("RuntimeDb 初始化失败，Master 将继续运行但无本机状态投影");
    }
    m_jobRegistry = std::make_unique<JobRegistry>(m_opts.masterConfig.jobRegistry);
    m_workerService = std::make_unique<WorkerService>(m_opts.masterConfig.workerService, *m_jobRegistry, *m_runtimeDb);
    m_taskClient = std::make_unique<WorkerTaskClient>(m_opts.masterConfig.channel);
    m_workerClient = std::make_unique<WorkerClient>(
        WorkerClientOptions{m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.timeoutMs});
    m_probeClient = std::make_unique<WorkerProbeClient>(WorkerProbeClientOptions{
        m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.getTaskTimeoutMs});

    auto* taskClient = m_taskClient.get();
    auto* workerClient = m_workerClient.get();
    JobExecutionPort executionPort;
    executionPort.startTask = [taskClient](const WorkerDispatchTarget& target, const StartTaskCommand& command) {
        return taskClient->StartTask(target, command);
    };
    executionPort.calculate = [workerClient](const WorkerDispatchTarget& target, const CalculateCommand& command) {
        return workerClient->Calculate(target, command);
    };
    executionPort.getTask = [taskClient](const WorkerDispatchTarget& target, const QueryTaskCommand& command) {
        return taskClient->GetTask(target, command);
    };
    m_jobService = std::make_unique<JobService>(*m_jobRegistry, *m_workerService, std::move(executionPort));
    m_httpGateway = std::make_unique<HttpGateway>(*m_workerService, *m_jobService);
    m_workerReportRpc = std::make_unique<WorkerReportRpc>(*m_workerService, *m_jobService);
    m_masterControlV2Rpc = std::make_unique<MasterControlV2Rpc>(
        *m_workerService, [this](const std::string& endpoint) { return m_probeClient->Probe(endpoint); });
}

bool MasterApp::RegisterLocked()
{
    brpc::ServiceOptions httpOptions;
    httpOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    httpOptions.restful_mappings = kMasterRestfulMapping;
    httpOptions.allow_http_body_to_pb = false;
    if (m_httpServer->AddService(m_httpGateway.get(), httpOptions) != 0) {
        ERRLOG("北向 HTTP 服务注册失败");
        return false;
    }

    brpc::ServiceOptions controlOptions;
    controlOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    if (m_workerControlServer->AddService(m_workerReportRpc.get(), controlOptions) != 0) {
        ERRLOG("Worker 控制服务注册失败");
        return false;
    }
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
    if (m_httpServer->Start(m_opts.port, &serverOptions) != 0) {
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
    std::shared_ptr<brpc::Server> server;
    {
        std::lock_guard<std::mutex> lock(m_lifecycleMutex);
        if (m_state != State::kRunning) {
            return;
        }
        server = m_httpServer;
    }
    server->RunUntilAskedToQuit();
}

void MasterApp::ResetLocked()
{
    if (m_runtimeDb && m_runtimeDb->IsAvailable() && !SetReadyLocked(false)) {
        WARNLOG("RuntimeDb ready=0 投影失败");
    }
    if (m_httpStarted && m_httpServer) {
        m_httpServer->Stop(0);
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
    m_workerReportRpc.reset();
    m_jobService.reset();
    m_workerClient.reset();
    m_taskClient.reset();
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

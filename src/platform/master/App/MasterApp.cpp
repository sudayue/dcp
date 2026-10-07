/**
 * @file MasterApp.cpp
 * @brief Master 进程生命周期实现
 */

#include "MasterApp.h"

#include <exception>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

#include <brpc/protocol.h>
#include <brpc/server.h>
#include <unistd.h>

#include "Log/Log.h"
#include "rpc/http/HttpGateway.h"
#include "rpc/http/HttpServer.h"
#include "rpc/node/MasterControlRpc.h"
#include "rpc/node/WorkerClient.h"
#include "rpc/node/WorkerProbeClient.h"
#include "runtime/job/JobRegistry.h"
#include "runtime/job/JobService.h"
#include "runtime/node/WorkerService.h"
#include "runtime/projection/RuntimeDb.h"

namespace dcp {
struct MasterApp::Impl
{
    Impl(const MasterAppOptions& opts);
    ~Impl();
    bool Start();
    void Close();
    void Stop();
    void RunUntilAskedToQuit();
    bool SetReady(bool ready);
    bool IsWorkerRegistered(const std::string& endpoint) const;

    enum class State
    {
        kStopped,
        kStarting,
        kRunning,
        kClosing,
        kStopping,
    };

    void BuildLocked();
    bool RegisterLocked();
    bool StartServicesLocked();
    bool SetReadyLocked(bool ready);
    void CloseLocked();
    void ResetLocked();

    MasterAppOptions m_opts;
    mutable std::mutex m_lifecycleMutex;
    State m_state = State::kStopped;
    bool m_httpStarted = false;
    bool m_workerControlStarted = false;
    std::unique_ptr<RuntimeDb> m_runtimeDb;
    std::unique_ptr<JobResultStore> m_resultStore;
    std::unique_ptr<JobRegistry> m_jobRegistry;
    std::unique_ptr<WorkerService> m_workerService;
    std::unique_ptr<WorkerClient> m_workerClient;
    std::unique_ptr<WorkerProbeClient> m_probeClient;
    std::unique_ptr<JobService> m_jobService;
    std::unique_ptr<HttpGateway> m_httpGateway;
    std::unique_ptr<MasterControlRpc> m_masterControlRpc;
    std::unique_ptr<HttpServer> m_httpServer;
    std::shared_ptr<brpc::Server> m_workerControlServer;
};

MasterApp::Impl::Impl(const MasterAppOptions& opts)
    : m_opts(opts)
{
}

MasterApp::Impl::~Impl()
{
    Stop();
}

void MasterApp::Impl::BuildLocked()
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
    m_resultStore = std::make_unique<JobResultStore>(m_opts.masterConfig.resultStore);
    m_jobRegistry = std::make_unique<JobRegistry>(m_opts.masterConfig.jobRegistry, *m_resultStore);
    // WorkerClient / WorkerProbeClient 必须先于 WorkerService 构造：会话移除回调需捕获
    // WorkerClient 指针，使心跳过期/实例替换/显式失效能同步清理 Channel 缓存
    m_workerClient = std::make_unique<WorkerClient>(
        WorkerClientOptions{m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.timeoutMs}
    );
    m_probeClient = std::make_unique<WorkerProbeClient>(WorkerProbeClientOptions{
        m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.probeTimeoutMs
    });

    auto* workerClient = m_workerClient.get();
    WorkerServiceOptions workerServiceOptions = m_opts.masterConfig.workerService;
    workerServiceOptions.sessionRemovedCallback = [workerClient](const WorkerSession& session) {
        workerClient->RemoveChannel(WorkerDispatchTarget{session.endpoint, session.instanceId});
    };
    m_workerService = std::make_unique<WorkerService>(workerServiceOptions, *m_runtimeDb);

    JobExecutionPort executionPort;
    executionPort.execute = [workerClient](
                                WorkerDispatchTarget target, execution_contract::ExecutionInvocation invocation,
                                JobTimePoint deadline, execution_contract::ExecutionDone done
                            ) {
        workerClient->ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
    };
    m_jobService = std::make_unique<JobService>(
        *m_jobRegistry, *m_workerService, std::move(executionPort), m_opts.masterConfig.jobService
    );
    m_httpGateway = std::make_unique<HttpGateway>(*m_workerService, *m_jobService, *m_resultStore);
    m_httpServer = std::make_unique<HttpServer>(m_opts.http);
    m_httpServer->SetReady(false);
    m_httpGateway->RegisterRoutes(*m_httpServer);
    m_masterControlRpc = std::make_unique<MasterControlRpc>(*m_workerService, [this](const std::string& endpoint) {
        return m_probeClient->Probe(endpoint);
    });
}

bool MasterApp::Impl::RegisterLocked()
{
    brpc::ServiceOptions controlOptions;
    controlOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    if (m_workerControlServer->AddService(m_masterControlRpc.get(), controlOptions) != 0) {
        ERRLOG("Worker v3 控制服务注册失败");
        return false;
    }
    return true;
}

bool MasterApp::Impl::StartServicesLocked()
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

bool MasterApp::Impl::Start()
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    if (m_state == State::kRunning) {
        return true;
    }
    if (m_state != State::kStopped) {
        return false;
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

bool MasterApp::Impl::SetReadyLocked(bool ready)
{
    if (m_httpServer) {
        m_httpServer->SetReady(ready);
    }
    if (!m_runtimeDb) {
        return true;
    }
    return m_runtimeDb->SetReady(ready);
}

bool MasterApp::Impl::SetReady(bool ready)
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    return SetReadyLocked(ready);
}

bool MasterApp::Impl::IsWorkerRegistered(const std::string& endpoint) const
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    return m_workerService && m_workerService->HasWorker(endpoint);
}

void MasterApp::Impl::RunUntilAskedToQuit()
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

void MasterApp::Impl::CloseLocked()
{
    if (m_jobService) {
        m_jobService->Close();
    }
    if (!SetReadyLocked(false)) {
        WARNLOG("RuntimeDb ready=0 投影失败");
    }
    if (m_httpStarted && m_httpServer) {
        m_httpServer->Stop();
    }
}

void MasterApp::Impl::Close()
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    if (m_state == State::kRunning) {
        m_state = State::kClosing;
    }
    CloseLocked();
}

void MasterApp::Impl::ResetLocked()
{
    CloseLocked();
    if (m_jobService) {
        m_jobService->Stop();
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

    // 顺序不变量：WorkerService::Stop() 必须早于下方 m_workerClient.reset()。
    // Stop 会 join 过期清扫 bthread，之后不再产生 sessionRemovedCallback；而该回调
    // 捕获了 WorkerClient 裸指针，先释放 client 会造成悬空调用
    if (m_workerService) {
        m_workerService->Stop();
    }
    m_httpGateway.reset();
    m_masterControlRpc.reset();
    m_jobService.reset();
    m_workerClient.reset();
    m_probeClient.reset();
    m_workerService.reset();
    m_jobRegistry.reset();
    m_resultStore.reset();
    if (m_runtimeDb) {
        m_runtimeDb->Close();
        m_runtimeDb.reset();
    }
    m_httpServer.reset();
    m_workerControlServer.reset();
}

void MasterApp::Impl::Stop()
{
    std::lock_guard<std::mutex> lock(m_lifecycleMutex);
    if (m_state == State::kStopped) {
        return;
    }
    m_state = State::kStopping;
    ResetLocked();
    m_state = State::kStopped;
}

MasterApp::MasterApp(const MasterAppOptions& opts)
    : m_impl(std::make_unique<Impl>(opts))
{
}
MasterApp::~MasterApp() = default;
bool MasterApp::Start()
{
    // 大结果（≤256MB）需跨 brpc 传输：抬高全局 max_body_size（默认 64MB）；
    // protobuf 单消息流上限由 brpc 依据该值自动放开，无需单独设置
    constexpr auto kBrpcMaxBodySize = 512ull * 1024 * 1024;
    if (brpc::FLAGS_max_body_size < kBrpcMaxBodySize) {
        brpc::FLAGS_max_body_size = kBrpcMaxBodySize;
    }
    return m_impl->Start();
}

void MasterApp::Close()
{
    m_impl->Close();
}

void MasterApp::Stop()
{
    m_impl->Stop();
}

void MasterApp::RunUntilAskedToQuit()
{
    m_impl->RunUntilAskedToQuit();
}

bool MasterApp::SetReady(bool ready)
{
    return m_impl->SetReady(ready);
}

bool MasterApp::IsWorkerRegistered(const std::string& endpoint) const
{
    return m_impl->IsWorkerRegistered(endpoint);
}
}  // namespace dcp

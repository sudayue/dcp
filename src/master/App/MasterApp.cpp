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

bool MasterApp::Start()
{
    if (m_started.load(std::memory_order_acquire)) {
        return true;
    }

    const auto resetServers = [this]() {
        m_httpServer = std::make_unique<brpc::Server>();
        m_workerControlServer = std::make_unique<brpc::Server>();
    };
    const auto resetComponents = [this]() {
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
            if (m_runtimeDb->IsAvailable()) {
                m_runtimeDb->SetReady(false);
            }
            m_runtimeDb->Close();
            m_runtimeDb.reset();
        }
        m_componentsInitialized = false;
    };
    const auto rollback = [&]() {
        resetServers();
        resetComponents();
        return false;
    };

    if (!m_componentsInitialized) {
        m_runtimeDb = std::make_unique<RuntimeDb>(m_opts.masterConfig.runtimeDb);
        if (!m_runtimeDb->Initialize(static_cast<int>(getpid()))) {
            WARNLOG("RuntimeDb 初始化失败，Master 将继续运行但无本机状态投影");
        }
        m_jobRegistry = std::make_unique<JobRegistry>(m_opts.masterConfig.jobRegistry);
        m_workerService =
            std::make_unique<WorkerService>(m_opts.masterConfig.workerService, *m_jobRegistry, *m_runtimeDb);
        m_taskClient = std::make_unique<WorkerTaskClient>(m_opts.masterConfig.channel);
        auto* taskClientPtr = m_taskClient.get();
        JobExecutionPort executionPort;
        executionPort.startTask = [taskClientPtr](const WorkerDispatchTarget& target, const StartTaskCommand& cmd) {
            return taskClientPtr->StartTask(target, cmd);
        };
        executionPort.calculate = [taskClientPtr](const WorkerDispatchTarget& target, const CalculateCommand& cmd) {
            return taskClientPtr->CalculateTask(target, cmd);
        };
        executionPort.getTask = [taskClientPtr](const WorkerDispatchTarget& target, const QueryTaskCommand& cmd) {
            return taskClientPtr->GetTask(target, cmd);
        };
        m_jobService = std::make_unique<JobService>(*m_jobRegistry, *m_workerService, std::move(executionPort));
        m_httpGateway = std::make_unique<HttpGateway>(*m_workerService, *m_jobService);
        m_workerReportRpc = std::make_unique<WorkerReportRpc>(*m_workerService, *m_jobService);
        m_componentsInitialized = true;
    }

    // allow_http_body_to_pb=false：HTTP body 由 HttpGateway 解析。
    brpc::ServiceOptions httpServiceOptions;
    httpServiceOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    httpServiceOptions.restful_mappings = kMasterRestfulMapping;
    httpServiceOptions.allow_http_body_to_pb = false;
    if (m_httpServer->AddService(m_httpGateway.get(), httpServiceOptions) != 0) {
        ERRLOG("北向 HTTP 服务注册失败");
        return rollback();
    }

    brpc::ServiceOptions workerControlOptions;
    workerControlOptions.ownership = brpc::SERVER_DOESNT_OWN_SERVICE;
    if (m_workerControlServer->AddService(m_workerReportRpc.get(), workerControlOptions) != 0) {
        ERRLOG("Worker 控制服务注册失败");
        return rollback();
    }

    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = 60;

    if (!m_workerService->Start()) {
        ERRLOG("WorkerService 后台过期扫描启动失败");
        return rollback();
    }
    if (!m_jobService->Start()) {
        ERRLOG("Job 服务后台扫描启动失败");
        return rollback();
    }
    if (m_workerControlServer->Start(m_opts.workerControlPort, &serverOptions) != 0) {
        ERRLOG("Worker 控制服务启动失败，端口可能被占用：%d", m_opts.workerControlPort);
        return rollback();
    }
    if (m_httpServer->Start(m_opts.port, &serverOptions) != 0) {
        ERRLOG("北向 HTTP 服务启动失败，端口可能被占用：%d", m_opts.port);
        m_workerControlServer->Stop(0);
        m_workerControlServer->Join();
        return rollback();
    }

    m_started.store(true, std::memory_order_release);
    // 分布式 Master 在自身核心服务完成后即可 ready；Standalone 需要等内嵌 Worker
    // 完成正式注册，因此通过 readyOnStart 延迟发布。
    if (m_opts.readyOnStart && !SetReady(true)) {
        WARNLOG("RuntimeDb ready 投影失败，Master 业务服务保持运行");
    }
    return true;
}

bool MasterApp::SetReady(bool ready)
{
    if (!m_runtimeDb || !m_runtimeDb->IsAvailable()) {
        return true;
    }
    return m_runtimeDb->SetReady(ready);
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
    if (!m_started.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    // 一进入停止流程即撤销 ready，再停止对外服务。
    if (!SetReady(false)) {
        WARNLOG("RuntimeDb ready=0 投影失败");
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

}  // namespace dcp

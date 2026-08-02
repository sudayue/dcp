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
    if (m_started) {
        return true;
    }

    if (!m_componentsInitialized) {
        m_runtimeDb = std::make_unique<RuntimeDb>(m_opts.masterConfig.runtimeDb);
        m_runtimeDb->Initialize(static_cast<int>(getpid()));
        m_jobRegistry = std::make_unique<JobRegistry>(m_opts.masterConfig.jobRegistry);
        m_workerService =
            std::make_unique<WorkerService>(m_opts.masterConfig.workerService, *m_jobRegistry, *m_runtimeDb);
        m_taskClient = std::make_unique<WorkerTaskClient>(m_opts.masterConfig.channel);
        auto* taskClientPtr = m_taskClient.get();
        m_executionPort.startTask = [taskClientPtr](const WorkerDispatchTarget& target, const StartTaskCommand& cmd) {
            return taskClientPtr->StartTask(target, cmd);
        };
        m_executionPort.calculate = [taskClientPtr](const WorkerDispatchTarget& target, const CalculateCommand& cmd) {
            return taskClientPtr->CalculateTask(target, cmd);
        };
        m_executionPort.getTask = [taskClientPtr](const WorkerDispatchTarget& target, const QueryTaskCommand& cmd) {
            return taskClientPtr->GetTask(target, cmd);
        };
        m_jobService = std::make_unique<JobService>(*m_jobRegistry, *m_workerService, m_executionPort);
        m_httpGateway = std::make_unique<HttpGateway>(*m_workerService, *m_jobService);
        m_workerReportRpc = std::make_unique<WorkerReportRpc>(*m_workerService, *m_jobService);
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

}  // namespace dcp

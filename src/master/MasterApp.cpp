/**
 * @file MasterApp.cpp
 * @brief Master 进程生命周期实现
 *
 * 负责 Master 进程的启动、运行和停止，配置独立南北向服务。
 *
 * @section master_app_impl_flow 启动流程
 *
 * 1. 构造 MasterApp：创建 JobManager 和 brpc::Server
 * 2. Start()：注册服务，设置 RESTful 路由，启动服务器
 * 3. RunUntilAskedToQuit()：阻塞等待退出信号
 * 4. Stop()：优雅停止服务器
 *
 * @see MasterApp.h
 * @see dcp::MasterHttpGateway
 * @see dcp::WorkerControlGateway
 */

#include "MasterApp.h"

#include <memory>
#include <unordered_set>

#include <brpc/controller.h>

#include "Log/Log.h"
#include "Scheduler/RemoteJobExecutor.h"
#include "worker_execution.pb.h"

namespace dcp {

/**
 * @brief 构造函数
 */
MasterApp::MasterApp(const MasterAppOptions& opts)
    : m_opts(opts), m_workerDirectory(std::make_shared<WorkerDirectory>())
{
}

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
 * @param executionPort 可选执行端口；未注入时创建 RemoteJobExecutor
 * @return true 表示启动成功，false 表示启动失败（服务已启动或初始化错误）
 * @note 如果服务已经启动，此方法会直接返回 true（幂等操作）
 * @note 失败可能原因：端口被占用、服务注册失败等
 */
bool MasterApp::Start(std::shared_ptr<ExecutionPort> executionPort)
{
    if (m_started) {
        return true;
    }

    if (!m_jobManagerInitialized) {
        m_workerChannelPool = std::make_unique<WorkerChannelPool>(
            WorkerChannelOptions{m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.timeoutMs,
                                 m_opts.masterConfig.channel.maxRetry});
        m_executionPort = std::move(executionPort);
        if (!m_executionPort) {
            m_executionPort = std::make_shared<RemoteJobExecutor>(
                [this](const std::string& pluginId,
                       const std::vector<std::string>& excludedEndpoints) -> std::optional<RemoteWorkerTarget> {
                    const std::unordered_set<std::string> excluded(excludedEndpoints.begin(), excludedEndpoints.end());
                    const auto target = m_workerDirectory->Select(pluginId, excluded);
                    if (!target.has_value()) {
                        return std::nullopt;
                    }
                    brpc::Channel* channel = m_workerChannelPool->GetChannel(target->endpoint);
                    if (channel == nullptr) {
                        return std::nullopt;
                    }
                    return RemoteWorkerTarget{target->endpoint, channel};
                },
                m_opts.masterConfig.dispatchMaxRetries);
        }
        m_jobManager = std::make_unique<JobManager>(m_executionPort, m_workerDirectory, m_workerDirectory);
        if (!m_jobManager->Init(m_opts.masterConfig.jobManager)) {
            ERRLOG("Master 作业模块初始化失败");
            return false;
        }
        m_routeJobCoordinator = std::make_unique<RouteJobCoordinator>(
            *m_workerDirectory,
            [this](const WorkerDispatchTarget& target, const std::string& jobId, const std::string& routeKey,
                   const std::string& payloadJson) {
                brpc::Channel* channel = m_workerChannelPool->GetChannel(target.endpoint);
                if (channel == nullptr) {
                    return RouteJobDispatchResult{dcp::v1::OPERATION_CODE_UNAVAILABLE, "无法连接选定的 Worker"};
                }
                dcp::v1::WorkerExecutionService_Stub stub(channel);
                brpc::Controller controller;
                dcp::v1::StartTaskRequest request;
                request.set_job_id(jobId);
                request.set_route_key(routeKey);
                request.set_payload_json(payloadJson);
                dcp::v1::StartTaskResponse response;
                stub.StartTask(&controller, &request, &response, nullptr);
                if (controller.Failed()) {
                    return RouteJobDispatchResult{dcp::v1::OPERATION_CODE_UNAVAILABLE,
                                                  "Worker StartTask RPC 失败: " + controller.ErrorText()};
                }
                return RouteJobDispatchResult{response.status().code(), response.status().message()};
            },
            [this](const WorkerDispatchTarget& target, const std::string& routeKey, const std::string& payloadJson) {
                brpc::Channel* channel = m_workerChannelPool->GetChannel(target.endpoint);
                if (channel == nullptr) {
                    return RouteCalculationDispatchResult{
                        dcp::v1::OPERATION_CODE_UNAVAILABLE, "无法连接选定的 Worker", {}};
                }
                dcp::v1::WorkerExecutionService_Stub stub(channel);
                brpc::Controller controller;
                dcp::v1::CalculateTaskRequest request;
                request.set_route_key(routeKey);
                request.set_payload_json(payloadJson);
                dcp::v1::CalculateTaskResponse response;
                stub.CalculateTask(&controller, &request, &response, nullptr);
                if (controller.Failed()) {
                    return RouteCalculationDispatchResult{dcp::v1::OPERATION_CODE_UNAVAILABLE,
                                                          "Worker CalculateTask RPC 失败: " + controller.ErrorText(),
                                                          {}};
                }
                RouteCalculationDispatchResult result;
                result.code = response.status().code();
                result.message = response.status().message();
                result.result.CopyFrom(response.result());
                return result;
            });
        m_httpGateway = std::make_unique<MasterHttpGateway>(*m_jobManager, *m_routeJobCoordinator, *m_workerDirectory);
        m_workerControlGateway =
            std::make_unique<WorkerControlGateway>(*m_workerDirectory, m_routeJobCoordinator.get());
        m_jobManagerInitialized = true;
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

    m_started = true;
    m_routeJobCoordinator->Start();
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
    if (!m_started)
        return;
    m_httpServer->Stop(0);
    m_workerControlServer->Stop(0);
    m_httpServer->Join();
    m_workerControlServer->Join();
    if (m_routeJobCoordinator) {
        m_routeJobCoordinator->Stop();
    }
    m_started = false;
}

}  // namespace dcp

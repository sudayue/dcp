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

#include <filesystem>
#include <memory>
#include <stdexcept>

#include <brpc/controller.h>

#include "Config/YamlReader.h"
#include "Log/Log.h"
#include "Scheduler/LegacyRouteResolver.h"
#include "worker_execution.pb.h"

namespace {
constexpr int kRefreshTaskTimeoutMs = 1000;  ///< 查询时刷新 Job 状态的 GetTask RPC 超时
}  // namespace

namespace dcp {

/**
 * @brief 构造函数
 */
MasterApp::MasterApp(const MasterAppOptions& opts)
    : m_opts(opts), m_workerDirectory(std::make_unique<WorkerDirectory>()),
      m_legacyResolver(std::make_unique<LegacyRouteResolver>(m_workerDirectory.get()))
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
        m_workerChannelPool = std::make_unique<WorkerChannelPool>(
            WorkerChannelOptions{m_opts.masterConfig.channel.connectTimeoutMs, m_opts.masterConfig.channel.timeoutMs,
                                 m_opts.masterConfig.channel.maxRetry});
        m_routeJobCoordinator = std::make_unique<RouteJobCoordinator>(
            m_workerDirectory.get(),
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
            },
            [this](const std::string& workerEndpoint, const std::string& workerInstanceId, const std::string& jobId) {
                (void)workerInstanceId;
                // 查询时按需刷新：向绑定 Worker 拉取 Job 最新状态，回填 Master 投影，
                // 防止 ReportJobEvent 临时丢失导致状态永久停滞。
                RefreshTaskResult result;
                brpc::Channel* channel = m_workerChannelPool->GetChannel(workerEndpoint);
                if (channel == nullptr) {
                    return result;
                }
                dcp::v1::WorkerExecutionService_Stub stub(channel);
                brpc::Controller controller;
                controller.set_timeout_ms(kRefreshTaskTimeoutMs);
                dcp::v1::GetTaskRequest request;
                request.set_job_id(jobId);
                dcp::v1::GetTaskResponse response;
                stub.GetTask(&controller, &request, &response, nullptr);
                if (controller.Failed()) {
                    return result;
                }
                result.fetched = true;
                result.state = response.state();
                result.progressPercent = response.progress_percent();
                result.result.CopyFrom(response.result());
                result.errorMessage = response.error_message();
                return result;
            });
        m_httpGateway = std::make_unique<MasterHttpGateway>(m_routeJobCoordinator.get(), m_legacyResolver.get());
        m_workerControlGateway = std::make_unique<WorkerControlGateway>(m_workerDirectory.get(), m_legacyResolver.get(),
                                                                         m_routeJobCoordinator.get());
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

MasterProcessConfig LoadMasterProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    MasterProcessConfig config;
    config.appOptions.port = reader.GetOr<int>("master.port", config.appOptions.port);
    config.appOptions.workerControlPort =
        reader.GetOr<int>("master.worker_control_port", config.appOptions.workerControlPort);
    config.appOptions.masterConfig.channel.connectTimeoutMs =
        reader.GetOr<int>("master.channel.connect_timeout_ms", config.appOptions.masterConfig.channel.connectTimeoutMs);
    config.appOptions.masterConfig.channel.timeoutMs =
        reader.GetOr<int>("master.channel.timeout_ms", config.appOptions.masterConfig.channel.timeoutMs);
    config.appOptions.masterConfig.channel.maxRetry =
        reader.GetOr<int>("master.channel.max_retry", config.appOptions.masterConfig.channel.maxRetry);
    config.logging = log::LoadLogConfig(reader);

    if (config.appOptions.port <= 0 || config.appOptions.port > 65535 || config.appOptions.workerControlPort <= 0 ||
        config.appOptions.workerControlPort > 65535 || config.appOptions.masterConfig.channel.connectTimeoutMs <= 0 ||
        config.appOptions.masterConfig.channel.timeoutMs <= 0 || config.appOptions.masterConfig.channel.maxRetry < 0) {
        throw std::runtime_error("Master 配置值超出允许范围");
    }
    return config;
}

}  // namespace dcp

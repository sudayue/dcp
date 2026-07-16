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

#include "Log/Log.h"

namespace dcp {

/**
 * @brief 构造函数
 */
MasterApp::MasterApp(const MasterAppOptions& opts)
    : m_opts(opts),
      m_jobManager(std::make_unique<JobManager>()),
      m_httpGateway(std::make_unique<MasterHttpGateway>(*m_jobManager)),
      m_workerControlGateway(std::make_unique<WorkerControlGateway>(*m_jobManager))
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
bool MasterApp::Start(std::shared_ptr<JobExecutor> executor)
{
    if (m_started) {
        return true;
    }

    if (!m_jobManagerInitialized) {
        // 若调用方传入 executor，Init() 进入单机模式；否则进入分布式模式。
        if (executor) {
            m_jobManager->SetExecutor(std::move(executor));
        }
        if (!m_jobManager->Init(m_opts.masterConfig)) {
            ERRLOG("Master 作业模块初始化失败");
            return false;
        }
        m_jobManagerInitialized = true;
    }
    m_workerControlGateway->Configure(m_opts.controlPlaneSecret);

    const auto resetServers = [this]() {
        m_httpServer = std::make_unique<brpc::Server>();
        m_workerControlServer = std::make_unique<brpc::Server>();
    };

    // 注册北向 HTTP 服务。
    // allow_http_body_to_pb = false：禁用自动 json2pb，HTTP body 保留在 attachment 中，
    // 由 MasterHttpGateway 规范化 input_payload（object/array → string）后解析。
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
    return true;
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
    m_started = false;
}

/**
 * @brief 解析并规范化监听地址
 *
 * 将用户指定的监听地址规范化，默认使用 0.0.0.0:8710。
 *
 * @param listenAddress 用户指定的监听地址
 * @return 规范化后的地址，如果输入为空则返回默认地址
 *
 * @note 当前实现直接返回输入，保留用于未来扩展（如支持域名解析）
 */
}  // namespace dcp

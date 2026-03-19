/**
 * @file MasterApp.cpp
 * @brief Master 进程生命周期实现
 *
 * 负责 Master 进程的启动、运行和停止，配置统一服务与 RESTful 路由映射。
 *
 * @section master_app_impl_flow 启动流程
 *
 * 1. 构造 MasterApp：创建 MasterServiceImpl 和 brpc::Server
 * 2. Start()：注册服务，设置 RESTful 路由，启动服务器
 * 3. RunUntilAskedToQuit()：阻塞等待退出信号
 * 4. Stop()：优雅停止服务器
 *
 * @see MasterApp.h
 * @see dcp::MasterService
 * @see dcp::MasterHttpServiceImpl
 */

#include "MasterApp.h"

#include <filesystem>
#include <gflags/gflags.h>

#include "utils/log.h"

DEFINE_string(master_plugin_dir, "./plugins", "Algorithm plugin directory for merge");

namespace dcp {

/**
 * @brief RESTful 路由映射表
 *
 * 定义 HTTP 路径到内部服务方法的映射关系。
 * 格式："URL路径 => 服务方法"
 *
 * 路由规则：
 * - /api/v1/jobs/submit => SubmitJob（提交作业，algorithm 在 Body 中指定）
 * - /api/v1/jobs/cancel => CancelJob（取消作业）
 * - /api/v1/jobs/status => QueryJob（查询作业，job_id 通过 Query 参数或 Body 传递）
 * - /api/v1/algorithms => ListAlgorithms（查询支持的算法列表）
 * - /api/v1/maintenance/cleanup => CleanupResults（清理过期结果）
 */
static const char* kRestfulMapping =
    "/api/v1/jobs/submit => SubmitJob, "
    "/api/v1/jobs/calculate => Calculate, "
    "/api/v1/jobs/cancel => CancelJob, "
    "/api/v1/jobs/status => QueryJob, "
    "/api/v1/algorithms => ListAlgorithms, "
    "/api/v1/maintenance/cleanup => CleanupResults";

/**
 * @brief 构造函数，使用 gflags 默认 Channel 配置
 */
MasterApp::MasterApp(int port)
    : m_port(port)
    , m_masterServiceImpl(std::make_unique<MasterServiceImpl>()) {}

/**
 * @brief 构造函数，使用指定 Channel 配置
 */
MasterApp::MasterApp(int port, const DispatchChannelOptions& channelOpts)
    : m_port(port)
    , m_masterServiceImpl(std::make_unique<MasterServiceImpl>(channelOpts)) {}

/**
 * @brief 析构函数
 *
 * 停止 Master 服务并释放资源。
 *
 * @note 会调用 Stop() 确保服务已停止
 */
MasterApp::~MasterApp() {
    Stop();
}

/**
 * @brief 启动 Master 服务
 *
 * 初始化并启动 brpc 服务器，注册统一服务。
 *
 * 执行流程：
 * 1. 检查是否已启动（幂等）
 * 2. 注册 MasterServiceImpl 服务
 * 3. 配置服务器选项（空闲超时等）
 * 4. 启动服务器监听
 *
 * @return true 表示启动成功，false 表示启动失败（服务已启动或初始化错误）
 * @note 如果服务已经启动，此方法会直接返回 true（幂等操作）
 * @note 失败可能原因：端口被占用、服务注册失败等
 */
bool MasterApp::Start() {
    if (m_started) {
        return true;
    }

    // 初始化 MasterServiceImpl（JobRuntime + dispatch Channel），失败则中止启动
    if (!m_masterServiceImpl->Init()) {
        ERRLOG("MasterServiceImpl init failed (check workers_list and config dir)");
        return false;
    }

    // Load plugins for merge support (non-fatal if no plugins found)
    m_pluginDir = FLAGS_master_plugin_dir;
    if (!std::filesystem::is_directory(m_pluginDir)) {
        std::error_code ec;
        std::filesystem::create_directories(m_pluginDir, ec);
        (void)ec;  // 创建失败时 LoadFromDirectory 会返回 false，仅产生 WARNLOG
    }
    if (m_pluginLoader.LoadFromDirectory(m_pluginDir)) {
        INFOLOG("Master loaded %zu plugin(s) for merge support",
                m_pluginLoader.ListAlgorithms().size());
    } else {
        WARNLOG("No plugins loaded from %s (merge will use fallback)", m_pluginDir.c_str());
    }

    // Inject PluginLoader into JobRuntime for merge calls
    if (m_masterServiceImpl && m_masterServiceImpl->GetJobRuntime()) {
        m_masterServiceImpl->GetJobRuntime()->SetPluginLoader(&m_pluginLoader);
    }

    // 注册统一服务（同时支持 HTTP 和 RPC）
    // brpc 会根据 kRestfulMapping 自动路由 HTTP 请求
    if (m_server->AddService(m_masterServiceImpl.get(), brpc::SERVER_DOESNT_OWN_SERVICE, kRestfulMapping, true) != 0) {
        ERRLOG("AddService failed");
        return false;
    }

    // 配置服务器选项
    brpc::ServerOptions options;
    options.idle_timeout_sec = 60;  // 空闲连接超时 60 秒

    // 启动服务器
    if (m_server->Start(m_port, &options) != 0) {
        ERRLOG("Server start failed (port %d may be in use)", static_cast<int>(m_port));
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
void MasterApp::RunUntilAskedToQuit() {
    if (!m_started) {
        return;
    }
    m_server->RunUntilAskedToQuit();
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
void MasterApp::Stop() {
    if (!m_started) return;
    m_server->Stop(0);   // 开始停止，不设置超时
    m_server->Join();    // 等待所有请求完成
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
std::string MasterApp::ResolveListenAddress(const std::string& listenAddress) const {
    if (!listenAddress.empty()) {
        return listenAddress;
    }
    return "";
}

}  // namespace dcp

/**
 * @file WorkerApp.cpp
 * @brief Worker 进程应用层封装实现文件
 *
 * 本文件实现了 WorkerApp 类的方法，包括配置解析、启动、主循环和停止等功能。
 *
 * @section worker_app_impl_flow 启动流程
 *
 * 1. 构造 WorkerApp：创建 BellhopAdapter、BrpcSchedulerClient
 * 2. Start()：连接 Master，注册 Worker，启动 RPC Server
 * 3. RunUntilAskedToQuit()：周期性发送心跳
 * 4. Stop()：注销 Worker，停止 RPC Server
 *
 * @see dcp::WorkerApp
 */

#include "WorkerApp.h"

#include <cstdlib>
#include <cstring>
#include <limits>

#include <gflags/gflags.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <butil/time.h>

#include "id/IdGenerator.h"

/// 最大并发任务数，默认 4
DEFINE_int32(max_concurrency, 4, "Max concurrent tasks");

namespace dcp {

/**
 * @brief 构造函数（使用 Options）
 *
 * 构造阶段仅做配置解析，不触发网络请求。
 * 这样单测可按需控制 Start()/RunUntilAskedToQuit() 调用时机。
 *
 * @param options 配置选项
 */
WorkerApp::WorkerApp(const Options& options)
    : m_masterAddress(options.masterAddress),
      m_workerEndpoint(options.workerEndpoint),
      m_workerVersion(options.workerVersion),
      m_heartbeatIntervalSec(5),
      m_stopTimeoutMs(options.stopTimeoutMs),
      m_bellhopAdapter(options.outputDir),
      m_schedulerClient(),
      m_workerRuntime(),
      m_rpcServer(),
      m_workerService() {
}

/**
 * @brief 构造函数（简化版）
 *
 * 构造阶段仅做配置解析，不触发网络请求。
 * 这样单测可按需控制 Start()/RunUntilAskedToQuit() 调用时机。
 *
 * @param masterAddress Master 地址
 * @param workerEndpoint Worker endpoint
 * @param workerVersion Worker 版本
 */
WorkerApp::WorkerApp(
    const std::string& masterAddress,
    const std::string& workerEndpoint,
    const std::string& workerVersion)
    : m_masterAddress(masterAddress.empty() ? "127.0.0.1:8710" : masterAddress),
      m_workerEndpoint(workerEndpoint.empty() ? "127.0.0.1:8720" : workerEndpoint),
      m_workerVersion(workerVersion.empty() ? "v1" : workerVersion),
      m_heartbeatIntervalSec(5),
      m_stopTimeoutMs(5000),
      m_bellhopAdapter("./outputs"),
      m_schedulerClient(),
      m_workerRuntime(),
      m_rpcServer(),
      m_workerService() {
}

/**
 * @brief 启动 Worker
 *
 * 执行流程：
 * 1. 幂等检查：避免重复初始化 channel 与 runtime
 * 2. 建立到 Master 的南向 RPC 连接
 * 3. 组装 Worker 执行运行时
 * 4. 注册 Worker
 * 5. 发送首次心跳
 * 6. 启动 RPC Server，用于接收 Master 的任务调用
 *
 * @return 状态字符串
 *   - "OK": 启动成功或重复启动
 *   - "INIT_SCHEDULER_CLIENT_FAILED": 初始化调度客户端失败
 *   - "REGISTER_FAILED": 注册 Worker 失败
 *   - "HEARTBEAT_FAILED": 首次心跳失败
 *   - "ADD_SERVICE_FAILED": 添加服务失败
 *   - "START_RPC_SERVER_FAILED": 启动 RPC Server 失败
 */
std::string WorkerApp::Start() {
    // 步骤 1：幂等启动检查，避免重复初始化 channel 与 runtime
    if (m_started) {
        return "OK";
    }

    // 步骤 2：建立到 Master 的南向 RPC 连接
    if (!m_schedulerClient.Init(m_masterAddress)) {
        return "INIT_SCHEDULER_CLIENT_FAILED";
    }

    // 步骤 3：组装 Worker 执行运行时，注入客户端与算法适配器
    m_workerRuntime.reset(
        new WorkerRuntime(
            m_workerEndpoint,
            m_workerVersion,
            &m_schedulerClient,
            m_bellhopAdapter));

    // 步骤 4：注册 Worker，获取 Master 分配的心跳周期建议
    const SimpleError registerError = m_workerRuntime->Register();
    if (registerError.code != 0) {
        return "REGISTER_FAILED";
    }

    m_heartbeatIntervalSec = m_schedulerClient.LastHeartbeatIntervalSec();

    const int maxConcurrency = FLAGS_max_concurrency > 0 ? FLAGS_max_concurrency : 4;

    // 步骤 5：立即发送一次心跳，尽快把 Worker 状态置为在线
    const SimpleError heartbeatError = m_workerRuntime->SendHeartbeat();
    if (heartbeatError.code != 0) {
        return "HEARTBEAT_FAILED";
    }

    // 步骤 6：启动 RPC Server，使用 brpc max_concurrency 做并发限流
    m_rpcServer.reset(new brpc::Server());
    m_workerService.reset(new WorkerServiceImpl(&m_bellhopAdapter, m_workerRuntime.get()));

    if (m_rpcServer->AddService(m_workerService.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        LOG(ERROR) << "Failed to add service to RPC server";
        return "ADD_SERVICE_FAILED";
    }

    brpc::ServerOptions serverOpts;
    serverOpts.max_concurrency = maxConcurrency;
    if (m_rpcServer->Start(m_workerEndpoint.c_str(), &serverOpts) != 0) {
        LOG(ERROR) << "Failed to start RPC server on: " << m_workerEndpoint;
        return "START_RPC_SERVER_FAILED";
    }

    // 获取实际监听的地址（处理端口 0 的情况）
    butil::EndPoint endpoint = m_rpcServer->listen_address();
    m_workerEndpoint = butil::endpoint2str(endpoint).c_str();
    LOG(INFO) << "RPC server started on: " << m_workerEndpoint;

    // TODO: 更新注册信息，告知 Master 新的 endpoint

    m_started = true;
    return "OK";
}

/**
 * @brief 调度下一次心跳
 *
 * 使用 bthread_timer_add 设置心跳定时器。
 */
void WorkerApp::ScheduleHeartbeat() {
    timespec ts = butil::seconds_from_now(m_heartbeatIntervalSec);
    if (bthread_timer_add(&m_heartbeatTimerId, ts, &WorkerApp::OnHeartbeatTimer, this) != 0) {
        LOG(ERROR) << "Failed to schedule heartbeat timer";
    }
}

/**
 * @brief 心跳定时器回调包装函数
 *
 * 静态函数，用于 bthread_timer_add 回调。
 * 检查 Worker 是否仍在运行，如果是则执行心跳并调度下一次。
 *
 * @param arg WorkerApp 实例指针
 */
void WorkerApp::OnHeartbeatTimer(void* arg) {
    auto* self = static_cast<WorkerApp*>(arg);
    // 检查是否仍在运行
    if (!self->m_started.load() || brpc::IsAskedToQuit()) {
        return;
    }
    // 执行心跳
    self->DoHeartbeat();
    // 调度下一次心跳
    self->ScheduleHeartbeat();
}

/**
 * @brief 执行心跳发送
 *
 * 向 Master 发送心跳，如果收到 kNotFound 错误（错误码 1002），
 * 表示 Worker 在 Master 侧已不存在（可能被清理），需要重新注册。
 *
 * 这是 Worker 端实现自动重注册的关键逻辑。
 */
void WorkerApp::DoHeartbeat() {
    if (!m_workerRuntime || !m_rpcServer) return;

    const SimpleError err = m_workerRuntime->SendHeartbeat();

    // 错误码 1002 = kNotFound，表示 Worker 在 Master 侧不存在
    if (err.code == 1002) {
        LOG(WARNING) << "Worker not found in Master, re-registering...";
        const SimpleError regErr = m_workerRuntime->Register();
        if (regErr.code == 0) {
            LOG(INFO) << "Re-registration successful";
        } else {
            LOG(ERROR) << "Re-registration failed: " << regErr.message;
        }
    }
}

/**
 * @brief 主循环：周期心跳
 *
 * 启动心跳定时器，阻塞运行直到收到退出信号。
 */
void WorkerApp::RunUntilAskedToQuit() {
    if (!m_started || !m_workerRuntime || !m_rpcServer) {
        return;
    }

    ScheduleHeartbeat();
    m_rpcServer->RunUntilAskedToQuit();
}

/**
 * @brief 停止 Worker
 *
 * 按顺序停止各组件，确保所有异步任务完成后再销毁对象：
 * 1. 停止心跳定时器
 * 2. 向 Master 注销 Worker
 * 3. 停止 RPC Server，不再接收新请求
 * 4. 销毁 WorkerServiceImpl
 * 5. 停止 WorkerRuntime
 */
void WorkerApp::Stop() {
    LOG(INFO) << "Stopping WorkerApp...";

    // 步骤 1：停止心跳定时器
    if (m_heartbeatTimerId != 0) {
        bthread_timer_del(m_heartbeatTimerId);
        m_heartbeatTimerId = 0;
    }

    // 步骤 2：向 Master 注销 Worker
    if (m_workerRuntime && m_started) {
        const SimpleError unregError = m_workerRuntime->Unregister();
        if (unregError.code == 0) {
            LOG(INFO) << "Worker unregistered successfully";
        } else {
            LOG(WARNING) << "Failed to unregister worker: " << unregError.message;
        }
    }

    // 步骤 3：停止 RPC Server，不再接收新请求
    if (m_rpcServer) {
        m_rpcServer->Stop(0);  // 0 表示不等待，后续统一等待
        m_rpcServer.reset();
        LOG(INFO) << "RPC server stopped";
    }

    // 步骤 4：销毁 WorkerServiceImpl（薄适配层，无需等待）
    m_workerService.reset();

    // 步骤 5：停止 WorkerRuntime，等待任务完成
    if (m_workerRuntime) {
        m_workerRuntime->Stop();
        m_workerRuntime.reset();
    }

    m_started = false;
    LOG(INFO) << "WorkerApp stopped successfully";
}

}  // namespace dcp

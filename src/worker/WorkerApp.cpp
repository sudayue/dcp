/**
 * @file WorkerApp.cpp
 * @brief Worker 进程应用层封装实现文件
 *
 * 本文件实现了 WorkerApp 类的方法，包括配置解析、启动、主循环和停止等功能。
 *
 * @see dcp::WorkerApp
 */

#include "WorkerApp.h"

#include <cstdlib>
#include <cstring>
#include <limits>

#include <bthread/bthread.h>
#include <brpc/controller.h>
#include "id/IdGenerator.h"
#include "config/ConfigLoader.h"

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
    : m_started(false),
      m_managerAddress(options.managerAddress),
      m_workerEndpoint(options.workerEndpoint),
      m_workerVersion(options.workerVersion),
      m_idleSleepMs(options.idleSleepMs),
      m_heartbeatIntervalSec(5),
      m_maxConcurrency(options.maxConcurrency),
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
 * @param managerAddress Manager 地址
 * @param workerEndpoint Worker endpoint
 * @param workerVersion Worker 版本
 */
WorkerApp::WorkerApp(
    const std::string& managerAddress,
    const std::string& workerEndpoint,
    const std::string& workerVersion)
    : m_started(false),
      m_managerAddress(managerAddress.empty() ? "127.0.0.1:8710" : managerAddress),
      m_workerEndpoint(workerEndpoint.empty() ? "127.0.0.1:8720" : workerEndpoint),
      m_workerVersion(workerVersion.empty() ? "v1" : workerVersion),
      m_idleSleepMs(500),
      m_heartbeatIntervalSec(5),
      m_maxConcurrency(4),
      m_stopTimeoutMs(5000),
      m_bellhopAdapter("./outputs"),
      m_schedulerClient(),
      m_workerRuntime(),
      m_rpcServer(),
      m_workerService() {
}

/**
 * @brief 启动 Worker
 * @return 状态字符串
 *
 * 执行流程：
 * 1. 幂等检查：避免重复初始化 channel 与 runtime
 * 2. 建立到 manager 的 southbound RPC 连接
 * 3. 组装 worker 执行运行时
 * 4. 注册 worker
 * 5. 发送首次心跳
 * 6. 启动 RPC Server，用于接收 Manager 的任务调用
 */
std::string WorkerApp::Start() {
    // 幂等启动：避免重复初始化 channel 与 runtime。
    if (m_started) {
        return "OK";
    }

    // 第一步：建立到 manager 的 southbound RPC 连接。
    if (!m_schedulerClient.Init(m_managerAddress)) {
        return "INIT_SCHEDULER_CLIENT_FAILED";
    }

    // 第二步：组装 worker 执行运行时，注入客户端与算法适配器。
    m_workerRuntime.reset(
        new WorkerRuntime(
            m_workerEndpoint,
            m_workerVersion,
            &m_schedulerClient,
            m_bellhopAdapter,
            m_maxConcurrency));

    // 第三步：注册 worker，拿到 manager 分配的心跳周期建议。
    const SimpleError registerError = m_workerRuntime->Register();
    if (registerError.code != 0) {
        return "REGISTER_FAILED";
    }

    m_heartbeatIntervalSec = m_schedulerClient.LastHeartbeatIntervalSec();

    // 第四步：立即发送一次心跳，尽快把 worker 状态置为在线。
    uint32_t runningCount = m_workerRuntime->GetRunningTaskCount();
    uint32_t idleCount = m_workerRuntime->GetIdleSlotCount();
    const SimpleError heartbeatError = m_workerRuntime->SendHeartbeat(runningCount, idleCount);
    if (heartbeatError.code != 0) {
        return "HEARTBEAT_FAILED";
    }

    // 第五步：启动 RPC Server，用于接收 Manager 的任务调用
    m_rpcServer.reset(new brpc::Server());
    m_workerService.reset(new WorkerServiceImpl(&m_bellhopAdapter, m_workerRuntime.get()));

    if (m_rpcServer->AddService(m_workerService.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        LOG(ERROR) << "Failed to add service to RPC server";
        return "ADD_SERVICE_FAILED";
    }

    // 启动 RPC Server，监听在 workerEndpoint（端口为 0 时由系统分配）
    if (m_rpcServer->Start(m_workerEndpoint.c_str(), nullptr) != 0) {
        LOG(ERROR) << "Failed to start RPC server on: " << m_workerEndpoint;
        return "START_RPC_SERVER_FAILED";
    }

    // 获取实际监听的地址
    butil::EndPoint endpoint = m_rpcServer->listen_address();
    m_workerEndpoint = butil::endpoint2str(endpoint).c_str();
    LOG(INFO) << "RPC server started on: " << m_workerEndpoint;

    // 第六步：更新注册信息，告知 Manager 新的 endpoint
    // TODO: 可以选择再次调用 Register 或通过其他方式更新

    m_started = true;
    return "OK";
}

/**
 * @brief 主循环
 *
 * 周期性执行心跳，直到收到退出信号。
 * 任务执行由 WorkerServiceImpl 通过 ExecuteTask RPC 接收（Push 模式）。
 *
 * @note 未启动或 runtime 未就绪时直接返回，避免空指针访问
 * @note 心跳失败不立即退出进程，由后续循环继续重试，提升短抖动容忍度
 * @note Pull 模式（RunOnce）已移除，避免与 Push 模式冲突导致任务重复执行
 */
void WorkerApp::RunUntilAskedToQuit() {
    // 未启动或 runtime 未就绪时直接返回，避免空指针访问。
    if (!m_started || !m_workerRuntime) {
        return;
    }

    // Push 模式：任务由 Manager 主动推送，Worker 仅需心跳保活
    int64_t lastHeartbeatMs = 0;
    const int64_t heartbeatIntervalMs = m_heartbeatIntervalSec * 1000;

    while (!brpc::IsAskedToQuit()) {
        int64_t nowMs = butil::gettimeofday_ms();
        if (nowMs - lastHeartbeatMs >= heartbeatIntervalMs) {
            // 心跳失败不立即退出进程，由后续循环继续重试，提升短抖动容忍度。
            uint32_t runningCount = m_workerRuntime->GetRunningTaskCount();
            uint32_t idleCount = m_workerRuntime->GetIdleSlotCount();
            const SimpleError heartbeatError = m_workerRuntime->SendHeartbeat(runningCount, idleCount);
            if (heartbeatError.code == 0) {
                lastHeartbeatMs = nowMs;
            } else if (heartbeatError.code == 1002) {  // kNotFound = 1002
                // Worker 不在 Manager 记录中（可能被清理），主动重新注册
                LOG(WARNING) << "Worker not found in Manager, re-registering...";
                const SimpleError regError = m_workerRuntime->Register();
                if (regError.code == 0) {
                    LOG(INFO) << "Re-registration successful";
                    lastHeartbeatMs = nowMs;
                } else {
                    LOG(ERROR) << "Re-registration failed: " << regError.message;
                }
            }
        }

        // 任务通过 WorkerServiceImpl.ExecuteTask() 由 Manager 主动推送
        // 使用 bthread_usleep 休眠，避免忙等
        bthread_usleep(m_idleSleepMs * 1000);
    }
}

/**
 * @brief 停止 Worker
 *
 * 按顺序停止各组件，确保所有异步任务完成后再销毁对象：
 * 1. 停止 RPC Server，不再接收新请求
 * 2. 停止 WorkerRuntime 线程池，等待任务完成
 * 3. 销毁各组件对象
 */
void WorkerApp::Stop() {
    LOG(INFO) << "Stopping WorkerApp...";

    // 第一步：主动注销（优雅下线）
    if (m_workerRuntime && m_started) {
        const SimpleError unregError = m_workerRuntime->Unregister();
        if (unregError.code == 0) {
            LOG(INFO) << "Worker unregistered successfully";
        } else {
            LOG(WARNING) << "Failed to unregister worker: " << unregError.message;
        }
    }

    // 第二步：停止 RPC Server，不再接收新请求
    if (m_rpcServer) {
        m_rpcServer->Stop(0);  // 0 表示不等待，后续统一等待
        m_rpcServer.reset();
        LOG(INFO) << "RPC server stopped";
    }

    // 第三步：销毁 WorkerServiceImpl（薄适配层，无需等待）
    m_workerService.reset();

    // 第四步：停止 WorkerRuntime，等待任务完成
    if (m_workerRuntime) {
        m_workerRuntime->Stop();
        LOG(INFO) << "WorkerRuntime stopped, running tasks: "
                  << m_workerRuntime->GetRunningTaskCount();
        m_workerRuntime.reset();
    }

    m_started = false;
    LOG(INFO) << "WorkerApp stopped successfully";
}

}  // namespace dcp

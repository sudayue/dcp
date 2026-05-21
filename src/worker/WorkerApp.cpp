/**
 * @file WorkerApp.cpp
 * @brief Worker 进程应用层封装实现文件
 *
 * 本文件实现了 WorkerApp 类的方法，包括配置解析、启动、主循环和停止等功能。
 *
 * @section worker_app_impl_flow 启动流程
 *
 * 1. 构造 WorkerApp：创建 PluginRuntimeManager、WorkerSchedulerClient
 * 2. Start()：加载插件，连接 Master，注册 Worker，启动 RPC Server
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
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

#include "scheduler.pb.h"
#include "utils/log.h"

/// 最大并发作业数，默认 4
DEFINE_int32(max_concurrency, 4, "Max concurrent jobs");

DECLARE_string(output_dir);
DECLARE_string(plugin_dir);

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
      m_outputDir(options.outputDir),
      m_pluginDir(options.pluginDir),
      m_stopTimeoutMs(options.stopTimeoutMs),
      m_pluginRuntime(),
      m_schedulerClient(),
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
      m_outputDir(FLAGS_output_dir.empty() ? "./outputs" : FLAGS_output_dir),
      m_pluginDir(FLAGS_plugin_dir.empty() ? "./plugins" : FLAGS_plugin_dir),
      m_stopTimeoutMs(5000),
      m_pluginRuntime(),
      m_schedulerClient(),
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
 * 5. 启动 RPC Server，用于接收 Master 的任务调用
 *
 * @return true 启动成功或重复启动，false 启动失败
 */
bool WorkerApp::Start() {
    // 步骤 1：幂等启动检查，避免重复初始化 channel 与 runtime
    if (m_started) {
        return true;
    }

    // 步骤 2：加载插件目录（进程启动时一次性加载，必须在注册前完成）
    if (!m_pluginRuntime.LoadFromDirectory(m_pluginDir)) {
        ERRLOG("Failed to load plugins from: %s", m_pluginDir.c_str());
        return false;
    }

    // 步骤 3：建立到 Master 的南向 RPC 连接
    if (!m_schedulerClient.Init(m_masterAddress)) {
        return false;
    }

    // 步骤 4：注册 Worker，上报已加载的算法列表
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint(m_workerEndpoint);
    for (const auto& algo : m_pluginRuntime.ListAlgorithms()) {
        regReq.add_supported_algorithms(algo);
    }
    dcp::v1::RegisterWorkerResponse regResp;
    m_schedulerClient.RegisterWorker(regReq, &regResp);
    if (regResp.code() != 0) {
        return false;
    }

    const int maxConcurrency = FLAGS_max_concurrency > 0 ? FLAGS_max_concurrency : 4;

    // 步骤 5：启动 RPC Server，使用 brpc max_concurrency 做并发限流
    m_rpcServer.reset(new brpc::Server());
    m_workerService.reset(new WorkerServiceImpl(&m_pluginRuntime, m_outputDir));

    if (m_rpcServer->AddService(m_workerService.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("Failed to add service to RPC server");
        return false;
    }

    brpc::ServerOptions serverOpts;
    serverOpts.max_concurrency = maxConcurrency;
    if (m_rpcServer->Start(m_workerEndpoint.c_str(), &serverOpts) != 0) {
        ERRLOG("Failed to start RPC server on: %s", m_workerEndpoint.c_str());
        return false;
    }

    // 获取实际监听的地址（处理端口 0 由 OS 分配的情况）
    butil::EndPoint endpoint = m_rpcServer->listen_address();
    std::string actualEndpoint = butil::endpoint2str(endpoint).c_str();
    INFOLOG("RPC server started on: %s", actualEndpoint.c_str());

    // 仅端口 0 时实际监听地址与初次注册不同，需再次注册使 Master 获知真实 endpoint
    if (m_workerEndpoint != actualEndpoint) {
        dcp::v1::RegisterWorkerRequest reRegReq;
        reRegReq.set_endpoint(actualEndpoint);
        for (const auto& algo : m_pluginRuntime.ListAlgorithms()) {
            reRegReq.add_supported_algorithms(algo);
        }
        dcp::v1::RegisterWorkerResponse reRegResp;
        m_schedulerClient.RegisterWorker(reRegReq, &reRegResp);
        if (reRegResp.code() != 0) {
            WARNLOG("Re-register worker with actual endpoint failed: %s", reRegResp.message().c_str());
        }
        m_workerEndpoint = actualEndpoint;
    }

    m_started = true;
    return true;
}

/**
 * @brief 主循环
 *
 * 阻塞运行直到收到退出信号。
 */
void WorkerApp::RunUntilAskedToQuit() {
    if (!m_started || !m_rpcServer) {
        return;
    }

    m_rpcServer->RunUntilAskedToQuit();
}

/**
 * @brief 停止 Worker
 *
 * 按顺序停止各组件，确保所有异步任务完成后再销毁对象：
 * 1. 向 Master 注销 Worker
 * 2. 停止 RPC Server，不再接收新请求
 * 3. 销毁 WorkerServiceImpl
 */
void WorkerApp::Stop() {
    INFOLOG("Stopping WorkerApp...");

    // 步骤 1：向 Master 注销 Worker
    if (m_started) {
        dcp::v1::UnregisterWorkerRequest unregReq;
        unregReq.set_endpoint(m_workerEndpoint);
        dcp::v1::UnregisterWorkerResponse unregResp;
        m_schedulerClient.UnregisterWorker(unregReq, &unregResp);
        if (unregResp.code() == 0) {
            INFOLOG("Worker unregistered successfully");
        } else {
            WARNLOG("Failed to unregister worker: %s", unregResp.message().c_str());
        }
    }

    // 步骤 2：停止 RPC Server，等待进行中请求完成后销毁
    if (m_rpcServer) {
        m_rpcServer->Stop(0);   // 开始停止，不再接收新请求
        m_rpcServer->Join();    // 等待所有进行中请求完成，避免悬空指针
        m_rpcServer.reset();
        INFOLOG("RPC server stopped");
    }

    // 步骤 3：销毁 WorkerServiceImpl（薄适配层，无需等待）
    m_workerService.reset();
    m_pluginRuntime.StopAll();

    m_started = false;
    INFOLOG("WorkerApp stopped successfully");
}

}  // namespace dcp

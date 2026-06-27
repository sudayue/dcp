/**
 * @file WorkerApp.cpp
 * @brief Worker 进程应用层封装实现文件
 *
 * @section worker_app_impl_flow 启动流程
 *
 * 1. 构造 WorkerApp：创建 WorkerComponent、WorkerSchedulerClient
 * 2. Start()：解压 ZIP 插件包、连接 Master、注册 Worker、启动 RPC Server
 * 3. RunUntilAskedToQuit()：阻塞运行直到退出信号
 * 4. Stop()：停止 RPC Server → 注销 Worker → 清理运行时
 *
 * @see dcp::WorkerApp
 */

#include "WorkerApp.h"

#include <brpc/server.h>

#include "plugin/PluginUtils.h"
#include "PluginRegService.h"
#include "scheduler.pb.h"
#include "utils/log.h"

namespace dcp {

/**
 * @brief 构造函数（使用 Options）
 */
WorkerApp::WorkerApp(const Options& options)
    : m_masterAddress(options.masterAddress),
      m_workerEndpoint(options.workerEndpoint),
      m_maxConcurrency(options.maxConcurrency),
      m_schedulerClient(),
      m_rpcServer(),
      m_workerService()
{
}

WorkerApp::~WorkerApp()
{
    // 兜底：确保异常退出路径（栈展开 / 忘记显式调 Stop()）也能向 Master 注销
    // Stop() 内部检查 m_started 和 m_rpcServer，幂等安全
    Stop();
}

bool WorkerApp::Start()
{
    if (m_started) {
        return true;
    }

    // 步骤 1：扫描 ZIP 插件包目录，解压到 pluginDir（幂等：已解压则跳过）
    ExtractPluginZipsForStartup("Worker");

    if (!m_schedulerClient.Init(m_masterAddress)) {
        ERRLOG("Failed to init scheduler client: master=%s", m_masterAddress.c_str());
        return false;
    }

    // 步骤 2：向 Master 注册 Worker
    //
    // 模型 B 下插件在 Worker 启动后通过 RegisterModel 自注册，因此启动时
    // supported_algorithms 为空。分布式多 Worker 的 plugin_id -> Worker 路由
    // 后续扩展，当前阶段单 Worker 场景通过 endpoint 即可调度。
    auto makeRegisterRequest = [&](const std::string& endpoint) {
        dcp::v1::RegisterWorkerRequest req;
        req.set_endpoint(endpoint);
        return req;
    };

    dcp::v1::RegisterWorkerResponse regResp;
    m_schedulerClient.RegisterWorker(makeRegisterRequest(m_workerEndpoint), &regResp);
    if (regResp.code() != 0) {
        ERRLOG("Failed to register worker: endpoint=%s, msg=%s",
               m_workerEndpoint.c_str(), regResp.message().c_str());
        return false;
    }

    const int maxConcurrency = m_maxConcurrency > 0 ? m_maxConcurrency : 4;

    // 步骤 3：启动 RPC Server，同时暴露 WorkerService（给 Master）
    // 与 ModelRegistryService（给 PluginHost 自注册）
    m_rpcServer.reset(new brpc::Server());
    m_workerService.reset(new WorkerServiceImpl(&m_workerComponent));

    if (m_rpcServer->AddService(m_workerService.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("Failed to add WorkerService to RPC server");
        return false;
    }

    if (m_rpcServer->AddService(m_workerComponent.GetRegService(),
                                brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("Failed to add ModelRegistryService to RPC server");
        return false;
    }

    brpc::ServerOptions serverOpts;
    serverOpts.max_concurrency = maxConcurrency;
    if (m_rpcServer->Start(m_workerEndpoint.c_str(), &serverOpts) != 0) {
        ERRLOG("Failed to start RPC server on: %s", m_workerEndpoint.c_str());
        return false;
    }

    butil::EndPoint endpoint = m_rpcServer->listen_address();
    std::string actualEndpoint = butil::endpoint2str(endpoint).c_str();
    INFOLOG("RPC server started on: %s", actualEndpoint.c_str());

    if (m_workerEndpoint != actualEndpoint) {
        dcp::v1::RegisterWorkerResponse reRegResp;
        m_schedulerClient.RegisterWorker(makeRegisterRequest(actualEndpoint), &reRegResp);
        if (reRegResp.code() != 0) {
            WARNLOG("Re-register worker with actual endpoint failed: %s", reRegResp.message().c_str());
        }
        m_workerEndpoint = actualEndpoint;
    }

    m_started = true;
    return true;
}

void WorkerApp::RunUntilAskedToQuit()
{
    if (!m_started || !m_rpcServer) {
        return;
    }
    m_rpcServer->RunUntilAskedToQuit();
}

void WorkerApp::Stop()
{
    INFOLOG("Stopping WorkerApp...");

    // 步骤 1：停止接收新请求，等待进行中请求完成（先停收口，再注销，避免竞态）
    if (m_rpcServer) {
        m_rpcServer->Stop(0);
        m_rpcServer->Join();
        m_rpcServer.reset();
        INFOLOG("RPC server stopped");
    }

    // 步骤 2：向 Master 注销 Worker（RPC Server 已停，无新请求抵达）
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

    // 步骤 3：销毁 WorkerServiceImpl
    m_workerService.reset();

    // 步骤 4：清空 WorkerComponent 的路由表与 Channel 池
    m_workerComponent.StopAll();

    m_started = false;
    INFOLOG("WorkerApp stopped successfully");
}

}  // namespace dcp

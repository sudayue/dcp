/**
 * @file StandaloneApp.cpp
 * @brief 单机模式正式 Master/Worker 组合实现
 */

#include "StandaloneApp.h"

#include <exception>
#include <string>
#include <utility>

#include <brpc/server.h>
#include <bthread/bthread.h>

#include "App/StandaloneConfig.h"
#include "Log/Log.h"
#include "master/App/MasterApp.h"
#include "worker/App/WorkerApp.h"

namespace dcp {

StandaloneApp::StandaloneApp() = default;

StandaloneApp::StandaloneApp(Options options)
    : m_options(std::move(options))
{
}

StandaloneApp::~StandaloneApp()
{
    Stop();
}

bool StandaloneApp::Start()
{
    std::unique_lock<std::mutex> lock(m_lifecycleMutex);
    m_lifecycleCondition.wait(lock, [this] { return m_state != State::kStopping; });
    if (m_state == State::kRunning) {
        return true;
    }
    m_state = State::kStarting;
    ++m_generation;

    const auto rollback = [this]() {
        if (m_master) {
            m_master->Close();
        }
        if (m_worker) {
            m_worker->Stop();
            m_worker.reset();
        }
        if (m_master) {
            m_master->Stop();
            m_master.reset();
        }
        m_state = State::kStopped;
        m_drainedGeneration = m_generation;
        m_lifecycleCondition.notify_all();
        return false;
    };

    try {
        ValidateStandaloneOptions(m_options);

        MasterAppOptions masterOptions;
        masterOptions.masterConfig = m_options.masterConfig;
        masterOptions.http = m_options.http;
        masterOptions.port = m_options.port;
        masterOptions.workerControlPort = m_options.workerControlPort;
        masterOptions.readyOnStart = false;
        masterOptions.masterConfig.runtimeDb.dbPath = m_options.pluginRuntimeDatabasePath;
        masterOptions.masterConfig.runtimeDb.mode = "standalone";
        m_master = std::make_unique<MasterApp>(masterOptions);

        // Worker 的 MasterSession 通过同步 RPC 注册，因此必须先开放 Master 控制面。
        // readyOnStart=false 保证此时运维面仍为未就绪；只有内嵌 Worker 完成正式注册后才发布 ready。
        if (!m_master->Start()) {
            ERRLOG("Standalone Master 启动失败");
            return rollback();
        }
        if (m_options.failAfterMasterStart && m_options.failAfterMasterStart()) {
            ERRLOG("Standalone 启动故障注入：Master 启动后回滚");
            return rollback();
        }

        WorkerApp::Options workerOptions;
        workerOptions.masterControlAddress = "127.0.0.1:" + std::to_string(m_options.workerControlPort);
        workerOptions.workerEndpoint = m_options.workerEndpoint;
        workerOptions.maxInputBytes = m_options.workerMaxInputBytes;
        workerOptions.maxConcurrency = m_options.workerMaxConcurrency;
        workerOptions.allowedPluginEndpointHosts = m_options.allowedPluginEndpointHosts;
        workerOptions.pluginHeartbeatTimeoutMs = m_options.pluginHeartbeatTimeoutMs;
        m_worker = std::make_unique<WorkerApp>(workerOptions);
        if (!m_worker->Start()) {
            ERRLOG("Standalone Worker 启动失败，回滚 Master");
            return rollback();
        }

        if (!m_master->IsWorkerRegistered(m_options.workerEndpoint)) {
            ERRLOG("Standalone Worker 启动后未在 Master 登记：%s", m_options.workerEndpoint.c_str());
            return rollback();
        }
        if (!m_master->SetReady(true)) {
            WARNLOG("Standalone RuntimeDb ready 投影失败，业务服务保持运行");
        }
    } catch (const std::exception& error) {
        ERRLOG("Standalone 启动异常：%s", error.what());
        return rollback();
    } catch (...) {
        ERRLOG("Standalone 启动发生未知异常");
        return rollback();
    }

    m_state = State::kRunning;
    m_started.store(true, std::memory_order_release);
    INFOLOG(
        "Standalone ready: http=127.0.0.1:%d control=127.0.0.1:%d worker=%s", m_options.port,
        m_options.workerControlPort, m_options.workerEndpoint.c_str()
    );
    return true;
}

void StandaloneApp::RunUntilAskedToQuit()
{
    while (m_started.load(std::memory_order_acquire) && !brpc::IsAskedToQuit()) {
        bthread_usleep(100 * 1000);
    }
    if (brpc::IsAskedToQuit()) {
        Stop();
    }
}

void StandaloneApp::Stop()
{
    std::unique_ptr<WorkerApp> worker;
    std::unique_ptr<MasterApp> master;
    std::uint64_t generation;
    {
        std::unique_lock<std::mutex> lock(m_lifecycleMutex);
        generation = m_generation;
        if (m_state == State::kStopping) {
            m_lifecycleCondition.wait(lock, [this, generation] { return m_drainedGeneration >= generation; });
            return;
        }
        if (m_state == State::kStopped) {
            return;
        }
        m_state = State::kStopping;
        m_started.store(false, std::memory_order_release);
        worker = std::move(m_worker);
        master = std::move(m_master);
    }

    if (m_options.beforeStopDrain) {
        try {
            m_options.beforeStopDrain();
        } catch (...) {
            ERRLOG("Standalone 停止测试屏障异常，继续排空");
        }
    }

    // 逆序停止：先撤销 Worker 准入、刷新终态并注销，再停止 Master 控制面。
    if (master) {
        master->Close();
    }
    if (worker) {
        worker->Stop();
    }
    if (master) {
        master->Stop();
    }
    worker.reset();
    master.reset();
    {
        std::lock_guard<std::mutex> lock(m_lifecycleMutex);
        m_drainedGeneration = generation;
        m_state = State::kStopped;
        m_lifecycleCondition.notify_all();
    }
}

}  // namespace dcp

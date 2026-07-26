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

#include <filesystem>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>
#include <bthread/bthread.h>

#include "Config/YamlReader.h"
#include "PluginManager/PluginRegService.h"
#include "Runtime/WorkerRegistrationRecovery.h"
#include "Base/Uuid.h"
#include "Log/Log.h"

namespace dcp {

/**
 * @brief 构造函数（使用 Options）
 */
WorkerApp::WorkerApp(const Options& options)
    : m_masterControlAddress(options.masterControlAddress),
      m_workerEndpoint(options.workerEndpoint),
      m_workerInstanceId(GenerateUuidV4()),
      m_maxConcurrency(options.maxConcurrency),
      m_pluginDatabasePath(options.pluginDatabasePath),
      m_allowedPluginEndpointHosts(options.allowedPluginEndpointHosts),
      m_workerComponent(static_cast<std::size_t>(options.maxConcurrency > 0 ? options.maxConcurrency : 4),
                        options.pluginLeaseTtlMs, options.healthProbeIntervalMs),
      m_schedulerClient(),
      m_rpcServer()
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

    // 步骤 1：建立到 Master 的 RPC 连接
    if (!m_schedulerClient.Init(m_masterControlAddress)) {
        ERRLOG("调度客户端初始化失败：master=%s", m_masterControlAddress.c_str());
        return false;
    }

    // 在 Server 监听前完成元数据 Adapter 和回调装配，关闭注册成功但未持久化的竞态窗口。
    if (!m_workerComponent.InitDatabase(m_pluginDatabasePath)) {
        ERRLOG("插件元数据数据库初始化失败，执行面将以降级模式继续");
    }
    m_workerComponent.GetRegService()->SetPersistCallback(
        [this](const std::string& routeKey, int port, const std::string& version, int catalogId,
               const std::string& modelInfo, const std::vector<std::string>& algorithms, const std::string& type) {
            m_workerComponent.SavePlugin(routeKey, port, version, catalogId, modelInfo, algorithms, type);
        });
    m_workerComponent.GetRegService()->SetRemoveCallback(
        [this](const std::string& routeKey) { m_workerComponent.DeletePlugin(routeKey); });
    m_workerComponent.GetRegService()->SetAlgorithmsChangedCallback([this]() { this->NotifyAlgorithmsChanged(); });
    m_workerComponent.SetTaskLoadChangedCallback([this]() { this->NotifyAlgorithmsChanged(); });
    m_workerComponent.SetTaskEventCallback([this](const WorkerTaskEvent& event) {
        dcp::v1::ReportJobEventRequest request;
        request.set_endpoint(m_workerEndpoint);
        request.set_worker_instance_id(m_workerInstanceId);
        request.set_job_id(event.jobId);
        request.set_event_revision(event.eventRevision);
        request.set_state(event.state);
        request.set_progress_percent(event.progressPercent);
        request.mutable_result()->CopyFrom(event.result);
        request.set_error_message(event.errorMessage);
        dcp::v1::ReportJobEventResponse response;
        m_schedulerClient.ReportJobEvent(request, &response);
        if (response.status().code() != dcp::v1::OPERATION_CODE_OK &&
            response.status().code() != dcp::v1::OPERATION_CODE_NOT_SUPPORTED) {
            WARNLOG("任务状态事件上报失败: job_id=%s message=%s", event.jobId.c_str(),
                    response.status().message().c_str());
        }
    });
    m_workerComponent.GetRegService()->SetAllowedEndpointHosts(m_allowedPluginEndpointHosts);

    // 插件在 Worker 启动后自注册；能力变化通过快照上报，Master 按 route_key 调度。
    auto makeRegisterRequest = [&](const std::string& endpoint) {
        dcp::v1::RegisterWorkerRequest req;
        req.set_endpoint(endpoint);
        req.set_worker_instance_id(m_workerInstanceId);
        return req;
    };

    const int maxConcurrency = m_maxConcurrency > 0 ? m_maxConcurrency : 4;

    // 步骤 2：启动 RPC Server，同时暴露任务服务和插件注册服务。
    m_rpcServer.reset(new brpc::Server());
    m_workerExecutionService.reset(new WorkerExecutionServiceImpl(&m_workerComponent, m_workerInstanceId));

    if (m_rpcServer->AddService(m_workerExecutionService.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("WorkerExecutionService 注册到 RPC Server 失败");
        return false;
    }

    if (m_rpcServer->AddService(m_workerComponent.GetRegService(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        ERRLOG("PluginRegistryService 注册到 RPC Server 失败");
        return false;
    }

    brpc::ServerOptions serverOpts;
    serverOpts.max_concurrency = maxConcurrency;
    // 绑定到 m_workerEndpoint（端口 0 时由内核原子分配），读回真实监听地址。
    // 固定/动态端口统一此路径，无预分配端口、无 TOCTOU 竞争。
    if (m_rpcServer->Start(m_workerEndpoint.c_str(), &serverOpts) != 0) {
        ERRLOG("Worker RPC Server 启动失败：%s", m_workerEndpoint.c_str());
        return false;
    }

    butil::EndPoint endpoint = m_rpcServer->listen_address();
    m_workerEndpoint = butil::endpoint2str(endpoint).c_str();
    INFOLOG("RPC server started on: %s", m_workerEndpoint.c_str());

    // 步骤 3：用真实监听地址向 Master 注册 Worker（server 已 listen，地址必定可达）
    dcp::v1::RegisterWorkerResponse regResp;
    m_schedulerClient.RegisterWorker(makeRegisterRequest(m_workerEndpoint), &regResp);
    if (regResp.code() != 0) {
        ERRLOG("Worker 注册失败：endpoint=%s message=%s", m_workerEndpoint.c_str(), regResp.message().c_str());
        return false;
    }
    m_masterEpoch = regResp.master_epoch();

    // 启动常驻上报 bthread（事件驱动 + 去抖 + 指数退避，生命周期受控）
    StartReportBthread();

    // 启动健康探测（层 3）：清理崩溃且永不重注册的插件残留路由
    m_workerComponent.StartHealthProbe();
    m_workerComponent.StartTaskMonitor();

    // 触发一次启动全量补报（覆盖 Master 后启动 / 重启后 Worker 无事件驱动的窗口）
    NotifyAlgorithmsChanged();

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
    INFOLOG("Stopping...");

    // 步骤 1：停止接收新请求，等待进行中请求完成（先停收口，再注销，避免竞态）
    if (m_rpcServer) {
        m_rpcServer->Stop(0);
        m_rpcServer->Join();
        m_rpcServer.reset();
        INFOLOG("Worker RPC Server 已停止");
    }

    // 步骤 2：向 Master 注销 Worker（RPC Server 已停，无新请求抵达）
    if (m_started) {
        dcp::v1::UnregisterWorkerRequest unregReq;
        unregReq.set_endpoint(m_workerEndpoint);
        unregReq.set_worker_instance_id(m_workerInstanceId);
        dcp::v1::UnregisterWorkerResponse unregResp;
        m_schedulerClient.UnregisterWorker(unregReq, &unregResp);
        if (unregResp.code() == 0) {
            INFOLOG("Worker 注销成功");
        } else {
            WARNLOG("Worker 注销失败：%s", unregResp.message().c_str());
        }
    }

    // 步骤 3：停止并 join 上报 bthread，确保不再访问 m_workerComponent / m_schedulerClient
    // （必须在销毁成员前完成，避免 UAF）
    StopReportBthread();

    // 步骤 4：销毁 WorkerExecutionServiceImpl
    m_workerExecutionService.reset();

    // 步骤 5：清空 WorkerComponent 的路由表与 Channel 池（内含 StopHealthProbe）
    m_workerComponent.StopAll();

    m_started = false;
    INFOLOG("Worker 已停止");
}

void* WorkerApp::ReportAlgorithmsRoutine(void* arg)
{
    auto* self = static_cast<WorkerApp*>(arg);

    // 退避参数：失败后指数退避补报，成功后重置
    constexpr int64_t kDebounceUs = 200 * 1000LL;  // 去抖 200ms，合并短时突发
    constexpr int64_t kInitBackoffUs = 1 * 1000 * 1000LL;
    constexpr int64_t kMaxBackoffUs = 30 * 1000 * 1000LL;
    int64_t backoffUs = kInitBackoffUs;

    while (true) {
        // 事件触发或每 10 秒周期上报，确保 Master 重启后自动重建目录。
        std::unique_lock<bthread::Mutex> lock(self->m_reportMutex);
        self->m_reportCv.wait_for(lock, 10 * 1000 * 1000LL);
        if (self->m_reportStopping) {
            break;
        }
        self->m_reportPending = false;
        lock.unlock();

        // 去抖：吸收短时多个注册/注销事件，合并为一次全量上报
        bthread_usleep(kDebounceUs);
        if (self->m_reportStopping) {
            break;
        }

        lock.lock();
        const std::uint64_t revision = self->m_snapshotRevision;
        lock.unlock();

        const auto plugins = self->m_workerComponent.ListLivePluginInfos();
        const auto routeKeys = self->m_workerComponent.ListSupportedRouteKeys();
        dcp::v1::ReportWorkerSnapshotRequest req;
        req.set_endpoint(self->m_workerEndpoint);
        req.set_worker_instance_id(self->m_workerInstanceId);
        req.set_revision(revision);
        for (const auto& routeKey : routeKeys) {
            req.add_supported_route_keys(routeKey);
        }
        req.set_active_tasks(static_cast<std::uint32_t>(self->m_workerComponent.ActiveTaskCount()));
        req.set_max_tasks(static_cast<std::uint32_t>(self->m_workerComponent.MaxTaskCount()));
        for (const auto& plugin : plugins) {
            req.add_plugins()->CopyFrom(plugin);
        }

        dcp::v1::ReportWorkerSnapshotResponse resp;
        self->m_schedulerClient.ReportWorkerSnapshot(req, &resp);
        dcp::v1::ReportWorkerSnapshotResponse retryResponse;
        const WorkerRegistrationRecoveryResult recovery = RecoverWorkerRegistrationAndReplay(
            req, resp, self->m_workerEndpoint, self->m_workerInstanceId,
            [self](const dcp::v1::RegisterWorkerRequest& request, dcp::v1::RegisterWorkerResponse* response) {
                self->m_schedulerClient.RegisterWorker(request, response);
            },
            [self](const dcp::v1::ReportWorkerSnapshotRequest& request,
                   dcp::v1::ReportWorkerSnapshotResponse* response) {
                self->m_schedulerClient.ReportWorkerSnapshot(request, response);
            },
            [self]() { return self->m_reportStopping.load(); }, &retryResponse);
        if (recovery.status == WorkerRegistrationRecoveryStatus::kEndpointOccupied) {
            ERRLOG("Worker 条件恢复注册失败，endpoint 已由其他实例占用：endpoint=%s instance_id=%s",
                   self->m_workerEndpoint.c_str(), self->m_workerInstanceId.c_str());
            brpc::AskToQuit();
            break;
        }
        if (recovery.status == WorkerRegistrationRecoveryStatus::kSessionConflict) {
            ERRLOG("Worker 快照被拒绝，endpoint 已由其他实例占用：endpoint=%s instance_id=%s",
                   self->m_workerEndpoint.c_str(), self->m_workerInstanceId.c_str());
            brpc::AskToQuit();
            break;
        }
        if (recovery.status == WorkerRegistrationRecoveryStatus::kInvalidSnapshot) {
            ERRLOG("Worker 快照字段无效，不再重试：endpoint=%s instance_id=%s message=%s",
                   self->m_workerEndpoint.c_str(), self->m_workerInstanceId.c_str(), resp.status().message().c_str());
            brpc::AskToQuit();
            break;
        }
        if (recovery.status == WorkerRegistrationRecoveryStatus::kRecovered) {
            self->m_masterEpoch = recovery.masterEpoch;
            if (!recovery.snapshotReplayed) {
                break;
            }
            resp = std::move(retryResponse);
            if (resp.status().code() == dcp::v1::OPERATION_CODE_ALREADY_EXISTS ||
                resp.status().code() == dcp::v1::OPERATION_CODE_INVALID_ARGUMENT) {
                ERRLOG("Worker 恢复注册后的快照重放被永久拒绝：endpoint=%s instance_id=%s message=%s",
                       self->m_workerEndpoint.c_str(), self->m_workerInstanceId.c_str(),
                       resp.status().message().c_str());
                brpc::AskToQuit();
                break;
            }
        }
        if (resp.status().code() == dcp::v1::OPERATION_CODE_OK) {
            if (!resp.master_epoch().empty() && resp.master_epoch() != self->m_masterEpoch) {
                INFOLOG("检测到 Master epoch 变化，完整快照已重建: old=%s new=%s", self->m_masterEpoch.c_str(),
                        resp.master_epoch().c_str());
                self->m_masterEpoch = resp.master_epoch();
            }
            INFOLOG("Worker 插件快照已上报: endpoint=%s revision=%llu count=%zu", self->m_workerEndpoint.c_str(),
                    static_cast<unsigned long long>(revision), plugins.size());
            backoffUs = kInitBackoffUs;
            continue;
        }

        // 失败：指数退避后重试（覆盖 Master 后启动 / 重启 / 持续不可达）
        WARNLOG("Worker 插件快照上报失败：endpoint=%s message=%s，将在 %lldms 后重试", self->m_workerEndpoint.c_str(),
                resp.status().message().c_str(), static_cast<long long>(backoffUs / 1000));
        bthread_usleep(backoffUs);
        if (self->m_reportStopping) {
            break;
        }
        backoffUs = std::min(backoffUs * 2, kMaxBackoffUs);
        // 标记待上报，使下一轮循环立即进入上报（而非阻塞等新事件）
        lock.lock();
        self->m_reportPending = true;
        lock.unlock();
    }
    return nullptr;
}

void WorkerApp::StartReportBthread()
{
    std::lock_guard<bthread::Mutex> lock(m_reportMutex);
    if (m_reportStarted) {
        return;
    }
    if (bthread_start_background(&m_reportBthread, nullptr, &WorkerApp::ReportAlgorithmsRoutine, this) != 0) {
        ERRLOG("Worker 快照上报 bthread 启动失败：endpoint=%s", m_workerEndpoint.c_str());
        return;
    }
    m_reportStarted = true;
}

void WorkerApp::StopReportBthread()
{
    {
        std::lock_guard<bthread::Mutex> lock(m_reportMutex);
        if (!m_reportStarted) {
            return;
        }
        m_reportStopping = true;
        m_reportCv.notify_all();
    }
    bthread_join(m_reportBthread, nullptr);
    m_reportStarted = false;
    m_reportStopping = false;
}

void WorkerApp::NotifyAlgorithmsChanged()
{
    std::lock_guard<bthread::Mutex> lock(m_reportMutex);
    if (m_reportStopping) {
        // 已停止，不再触发上报
        return;
    }
    ++m_snapshotRevision;
    m_reportPending = true;
    m_reportCv.notify_one();
}

WorkerProcessConfig LoadWorkerProcessConfig(const std::filesystem::path& path)
{
    const YamlReader reader(path);
    WorkerProcessConfig config;
    auto& appOptions = config.appOptions;
    reader.Fill("worker.master_control_address", appOptions.masterControlAddress);
    reader.Fill("worker.endpoint", appOptions.workerEndpoint);
    reader.Fill("worker.max_concurrency", appOptions.maxConcurrency);
    reader.Fill("worker.plugin_database_path", appOptions.pluginDatabasePath);
    reader.Fill("worker.allowed_plugin_endpoint_hosts", appOptions.allowedPluginEndpointHosts);
    reader.Fill("worker.plugin_lease_ttl_ms", appOptions.pluginLeaseTtlMs);
    reader.Fill("worker.health_probe_interval_ms", appOptions.healthProbeIntervalMs);
    config.logging = log::LoadLogConfig(reader);

    if (appOptions.masterControlAddress.empty() || appOptions.workerEndpoint.empty() ||
        appOptions.maxConcurrency <= 0 || appOptions.pluginDatabasePath.empty() || appOptions.pluginLeaseTtlMs <= 0 ||
        appOptions.healthProbeIntervalMs <= 0) {
        throw std::runtime_error("Worker 配置值无效");
    }
    return config;
}

}  // namespace dcp

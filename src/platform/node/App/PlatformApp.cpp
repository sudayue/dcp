#include "PlatformApp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

#include <brpc/protocol.h>
#include <brpc/server.h>
#include <unistd.h>

#include "Config/YamlReader.h"
#include "Identity/Uuid.h"
#include "Log/Log.h"
#include "Net/Endpoint.h"
#include "master/Http/HttpGateway.h"
#include "master/Job/JobRegistry.h"
#include "master/Job/JobService.h"
#include "master/Runtime/RuntimeDb.h"
#include "master/Worker/MasterControlRpc.h"
#include "master/Worker/WorkerClient.h"
#include "master/Worker/WorkerProbeClient.h"
#include "master/Worker/WorkerService.h"
#include "worker/Master/MasterSession.h"
#include "worker/Plugin/PluginClient.h"
#include "worker/Plugin/PluginDirectory.h"
#include "worker/Plugin/PluginRegistrationRpc.h"
#include "worker/Plugin/PluginService.h"
#include "worker/Task/TaskService.h"
#include "worker/Task/WorkerExecutionRpc.h"

namespace dcp {
namespace {
bool HasControl(PlatformRole role)
{
    return role == PlatformRole::kCombined || role == PlatformRole::kControl;
}

bool HasExecution(PlatformRole role)
{
    return role == PlatformRole::kCombined || role == PlatformRole::kExecution;
}
}  // namespace

void ValidatePlatformOptions(const PlatformOptions& options)
{
    if (!HasControl(options.role) && !HasExecution(options.role)) {
        throw std::invalid_argument("Platform 角色无效");
    }
    net::RequireFixed("Platform RPC endpoint", options.rpcEndpoint);
    if (options.nodeName.empty() || options.nodeName.size() > 128 || options.rpcThreads < 4 ||
        options.rpcThreads > 1024 || options.maxLiveSessions == 0 ||
        options.maxLiveSessions > static_cast<std::size_t>(std::numeric_limits<int>::max()) ||
        options.maxInputBytes == 0 || options.maxInputBytes > 256 * 1024 * 1024) {
        throw std::invalid_argument("Platform 名称、线程、会话或输入容量无效");
    }
    if (HasControl(options.role) && (options.httpPort <= 0 || options.httpPort > 65535)) {
        throw std::invalid_argument("Platform HTTP 端口无效");
    }
    if (options.role == PlatformRole::kExecution) {
        net::RequireFixed("Platform control endpoint", options.controlEndpoint);
        if (options.controlEndpoint == options.rpcEndpoint) {
            throw std::invalid_argument("execution 节点的控制地址不能指向自身");
        }
    }
    if (options.nodes.heartbeatTimeout <= std::chrono::seconds(1)) {
        throw std::invalid_argument("节点租约须长于本地心跳间隔");
    }
    ValidateMasterSessionPolicy(options.registration);
}

PlatformOptions LoadPlatformOptions(const std::filesystem::path& path)
{
    YamlReader reader(path);
    if (!reader.Contains("platform") || reader.Contains("master") || reader.Contains("worker") ||
        reader.Contains("standalone")) {
        throw std::invalid_argument("统一节点必须使用 platform 配置块，不能混用旧进程配置");
    }
    PlatformOptions options;
    const auto role = reader.GetOr<std::string>("platform.role", "combined");
    if (role == "control") {
        options.role = PlatformRole::kControl;
    } else if (role == "execution") {
        options.role = PlatformRole::kExecution;
    } else if (role != "combined") {
        throw std::invalid_argument("platform.role 必须为 combined/control/execution");
    }
    reader.Fill("platform.rpc_endpoint", options.rpcEndpoint);
    reader.Fill("platform.control_endpoint", options.controlEndpoint);
    reader.Fill("platform.node_name", options.nodeName);
    reader.Fill("platform.http_port", options.httpPort);
    reader.Fill("platform.rpc_threads", options.rpcThreads);
    reader.Fill("platform.max_live_sessions", options.maxLiveSessions);
    reader.Fill("platform.max_input_bytes", options.maxInputBytes);
    reader.Fill("platform.allowed_plugin_endpoint_hosts", options.allowedPluginEndpointHosts);
    options.projection.dbPath = reader.GetOr<std::string>("platform.projection_path", "data/platform_runtime.db");
    options.results.directory = reader.GetOr<std::string>("platform.result_directory", "data/job_results");
    options.projection.mode = "platform";
    options.dispatch.executor.maxInflight = reader.GetOr<std::size_t>("platform.root_dispatch_window", 1);
    options.dispatch.maxPayloadBytes = options.maxInputBytes;
    ValidatePlatformOptions(options);
    return options;
}

struct PlatformApp::Impl
{
    struct Components
    {
        std::string instanceId = GenerateUuidV4();
        std::atomic<std::uint64_t> localDispatches{0};
        std::unique_ptr<brpc::Server> rpc;
        bool rpcStarted = false;
        std::unique_ptr<RuntimeDb> projection;
        std::unique_ptr<JobResultStore> results;
        std::unique_ptr<JobRegistry> jobs;
        std::unique_ptr<WorkerClient> nodeClient;
        std::unique_ptr<WorkerProbeClient> nodeProbe;
        std::unique_ptr<WorkerService> nodes;
        std::unique_ptr<JobService> dispatcher;
        std::unique_ptr<HttpGateway> gateway;
        std::unique_ptr<HttpServer> http;
        std::unique_ptr<MasterControlRpc> controlRpc;
        std::unique_ptr<PluginDirectory> plugins;
        std::unique_ptr<PluginClient> pluginClient;
        std::unique_ptr<PluginService> pluginService;
        std::unique_ptr<TaskService> tasks;
        std::unique_ptr<PluginRegistrationRpc> registrationRpc;
        std::unique_ptr<WorkerExecutionRpc> executionRpc;
        std::unique_ptr<MasterSession> remoteSession;
        std::atomic<MasterSession*> reportTarget{nullptr};
        std::mutex reportMutex;
        std::condition_variable reportCondition;
        bool reportStopped = false;
        bool reportChanged = true;
        std::thread localSession;

        void Notify()
        {
            if (auto* target = reportTarget.load(std::memory_order_acquire)) {
                target->NotifyPluginsChanged();
            }
            std::lock_guard<std::mutex> lock(reportMutex);
            reportChanged = true;
            reportCondition.notify_all();
        }

        void RunLocalSession(const std::string& endpoint)
        {
            const WorkerSession session{endpoint, instanceId};
            std::uint64_t sequence = 0;
            std::unique_lock<std::mutex> lock(reportMutex);
            while (!reportStopped) {
                reportChanged = false;
                lock.unlock();
                nodes->TouchWorker(session);
                WorkerPluginReport report;
                report.session = session;
                report.reportSequence = ++sequence;
                for (auto& instance : pluginService->CaptureProjection().plugins) {
                    if (std::find(report.descriptors.begin(), report.descriptors.end(), instance.descriptor) ==
                        report.descriptors.end()) {
                        report.descriptors.push_back(std::move(instance.descriptor));
                    }
                }
                nodes->ApplyReleaseReport(report);
                lock.lock();
                reportCondition.wait_for(lock, std::chrono::seconds(1), [this] {
                    return reportStopped || reportChanged;
                });
            }
        }
    };

    explicit Impl(PlatformOptions value)
        : options(std::move(value))
    {
        ValidatePlatformOptions(options);
    }

    void Build(Components& current)
    {
        auto* components = &current;
        current.rpc = std::make_unique<brpc::Server>();
        if (HasExecution(options.role)) {
            current.plugins = std::make_unique<PluginDirectory>(
                PluginDirectoryOptions{std::chrono::milliseconds(10000), {}, options.maxInputBytes}
            );
            PluginClientOptions client;
            client.isCurrent = [components](const worker::RuntimeToken& token) {
                return components->plugins->Contains(token);
            };
            current.pluginClient = std::make_unique<PluginClient>(client);
            PluginServiceOptions service;
            service.removedCallback = [components](const worker::PluginRemoved& removed) {
                components->pluginClient->RemoveChannel({removed.instance.instanceId, removed.instance.rpcEndpoint});
            };
            service.pluginsChangedCallback = [components] { components->Notify(); };
            service.stoppingCallback = [components] { components->pluginClient->ClearChannels(); };
            current.pluginService = std::make_unique<PluginService>(
                service, *current.plugins,
                [components](
                    worker::PluginTarget target, execution_contract::ExecutionInvocation invocation,
                    worker::TimePoint deadline, execution_contract::ExecutionDone done
                ) {
                    components->pluginClient->ExecuteAsync(
                        std::move(target), std::move(invocation), deadline, std::move(done)
                    );
                }
            );
            current.tasks =
                std::make_unique<TaskService>(TaskServiceOptions{options.maxLiveSessions}, *current.pluginService);
            current.registrationRpc = std::make_unique<PluginRegistrationRpc>(
                *current.pluginService,
                [components](const std::string& endpoint) { return components->pluginClient->Probe(endpoint); }
            );
            current.registrationRpc->SetAllowedEndpointHosts(options.allowedPluginEndpointHosts);
            current.executionRpc =
                std::make_unique<WorkerExecutionRpc>(*current.tasks, current.instanceId, options.maxInputBytes);
            if (current.rpc->AddService(current.registrationRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
                current.rpc->AddService(current.executionRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
                throw std::runtime_error("Platform 执行服务注册失败");
            }
        }
        if (HasControl(options.role)) {
            current.projection = std::make_unique<RuntimeDb>(options.projection);
            if (current.projection->Initialize(static_cast<int>(getpid())) == RuntimeDbInitResult::kOwnerConflict) {
                throw std::runtime_error("Platform 投影目录已有活跃 owner");
            }
            current.results = std::make_unique<JobResultStore>(options.results);
            current.jobs = std::make_unique<JobRegistry>(options.jobs, *current.results);
            current.nodeClient = std::make_unique<WorkerClient>(WorkerClientOptions{});
            current.nodeProbe = std::make_unique<WorkerProbeClient>(WorkerProbeClientOptions{});
            auto nodes = options.nodes;
            nodes.sessionRemovedCallback = [components](const WorkerSession& session) {
                components->nodeClient->RemoveChannel({session.endpoint, session.instanceId});
            };
            current.nodes = std::make_unique<WorkerService>(nodes, *current.projection);
            JobExecutionPort execution;
            const auto endpoint = options.rpcEndpoint;
            execution.execute = [components, endpoint](
                                    WorkerDispatchTarget target, execution_contract::ExecutionInvocation invocation,
                                    JobTimePoint deadline, execution_contract::ExecutionDone done
                                ) {
                if (components->tasks && target.endpoint == endpoint &&
                    target.workerInstanceId == components->instanceId) {
                    ++components->localDispatches;
                    components->tasks->ExecuteAsync(std::move(invocation), deadline, std::move(done));
                } else {
                    components->nodeClient->ExecuteAsync(
                        std::move(target), std::move(invocation), deadline, std::move(done)
                    );
                }
            };
            current.dispatcher =
                std::make_unique<JobService>(*current.jobs, *current.nodes, std::move(execution), options.dispatch);
            current.gateway = std::make_unique<HttpGateway>(*current.nodes, *current.dispatcher, *current.results);
            current.http = std::make_unique<HttpServer>(options.http);
            current.http->SetReady(false);
            current.gateway->RegisterRoutes(*current.http);
            current.controlRpc =
                std::make_unique<MasterControlRpc>(*current.nodes, [components, endpoint](const std::string& target) {
                    if (components->tasks && target == endpoint) {
                        return WorkerProbeResult{
                            true,
                            components->instanceId,
                            static_cast<std::uint32_t>(components->tasks->MaxTaskCount()),
                            {}
                        };
                    }
                    return components->nodeProbe->Probe(target);
                });
            if (current.rpc->AddService(current.controlRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
                throw std::runtime_error("Platform 控制服务注册失败");
            }
        }
    }

    void StartComponents(Components& current)
    {
        if (current.pluginService && (!current.pluginService->Start() || !current.tasks->Start())) {
            throw std::runtime_error("Platform 执行能力启动失败");
        }
        if (current.nodes && (!current.nodes->Start() || !current.dispatcher->Start())) {
            throw std::runtime_error("Platform 控制能力启动失败");
        }
        brpc::ServerOptions rpcOptions;
        rpcOptions.num_threads = static_cast<int>(options.rpcThreads);
        if (current.rpc->Start(options.rpcEndpoint.c_str(), &rpcOptions) != 0) {
            throw std::runtime_error("Platform RPC endpoint 监听失败");
        }
        current.rpcStarted = true;
        if (current.executionRpc) {
            current.executionRpc->SetReady(true);
        }
        if (options.role == PlatformRole::kCombined) {
            if (!current.nodes
                     ->RegisterWorker(
                         options.rpcEndpoint, current.instanceId, static_cast<std::uint32_t>(options.maxLiveSessions)
                     )
                     .accepted) {
                throw std::runtime_error("Platform 本地节点登记失败");
            }
            current.localSession =
                std::thread([&current, endpoint = options.rpcEndpoint] { current.RunLocalSession(endpoint); });
        } else if (options.role == PlatformRole::kExecution) {
            MasterSessionOptions session;
            session.masterAddress = options.controlEndpoint;
            session.workerEndpoint = options.rpcEndpoint;
            session.workerInstanceId = current.instanceId;
            session.maxConcurrency = static_cast<int>(options.maxLiveSessions);
            session.policy = options.registration;
            current.remoteSession = std::make_unique<MasterSession>(session);
            current.reportTarget.store(current.remoteSession.get(), std::memory_order_release);
            if (!current.remoteSession->Start(*current.pluginService)) {
                throw std::runtime_error("Platform 向控制节点登记失败");
            }
        }
        if (current.http && !current.http->Start(options.httpPort)) {
            throw std::runtime_error("Platform HTTP 监听失败");
        }
        if (current.http) {
            current.http->SetReady(true);
            current.projection->SetReady(true);
        }
    }

    static void Drain(Components& current)
    {
        if (current.http) {
            current.http->SetReady(false);
            current.http->Stop();
        }
        if (current.dispatcher) {
            current.dispatcher->Close();
        }
        if (current.executionRpc) {
            current.executionRpc->SetReady(false);
        }
        if (current.tasks) {
            current.tasks->Close();
        }
        if (current.rpcStarted) {
            current.rpc->Stop(0);
        }
        if (current.dispatcher) {
            current.dispatcher->Stop();
        }
        if (current.tasks) {
            current.tasks->Stop();
        }
        if (current.rpcStarted) {
            current.rpc->Join();
        }
        if (current.http) {
            current.http->Join();
        }
        if (current.remoteSession) {
            current.remoteSession->Stop();
        }
        {
            std::lock_guard<std::mutex> lock(current.reportMutex);
            current.reportStopped = true;
            current.reportCondition.notify_all();
        }
        if (current.localSession.joinable()) {
            current.localSession.join();
        }
        current.reportTarget.store(nullptr, std::memory_order_release);
        if (current.pluginService) {
            current.pluginService->Stop();
        }
        if (current.nodes) {
            current.nodes->Stop();
        }
        if (current.projection) {
            current.projection->Close();
        }
        current.rpc.reset();
    }

    PlatformOptions options;
    mutable std::mutex mutex;
    std::condition_variable condition;
    bool stopping = false;
    std::uint64_t generation = 0;
    std::uint64_t drainedGeneration = 0;
    std::unique_ptr<Components> components;
};

PlatformApp::PlatformApp(PlatformOptions options)
    : m_impl(std::make_unique<Impl>(std::move(options)))
{
}

PlatformApp::~PlatformApp()
{
    Stop();
}

bool PlatformApp::Start(std::string& error)
{
    static std::once_flag transportConfigured;
    std::call_once(transportConfigured, [] {
        // 统一组合根不调用旧 App，因此也直接建立大结果的传输上限。
        constexpr auto kMaxBodyBytes = 512ULL * 1024 * 1024;
        if (brpc::FLAGS_max_body_size < kMaxBodyBytes) {
            brpc::FLAGS_max_body_size = kMaxBodyBytes;
        }
    });
    std::unique_lock<std::mutex> lock(m_impl->mutex);
    m_impl->condition.wait(lock, [this] { return !m_impl->stopping; });
    error.clear();
    if (m_impl->components) {
        return true;
    }
    auto components = std::make_unique<Impl::Components>();
    try {
        m_impl->Build(*components);
        m_impl->StartComponents(*components);
        m_impl->components = std::move(components);
        ++m_impl->generation;
        return true;
    } catch (const std::exception& failure) {
        error = failure.what();
    } catch (...) {
        error = "Platform 启动发生未知异常";
    }
    Impl::Drain(*components);
    return false;
}

void PlatformApp::Stop()
{
    std::unique_ptr<Impl::Components> components;
    std::uint64_t generation;
    {
        std::unique_lock<std::mutex> lock(m_impl->mutex);
        generation = m_impl->generation;
        if (m_impl->stopping) {
            // 等待这次 Stop 所见的旧代排空；重启抢先取得锁时也不能关闭新一代。
            m_impl->condition.wait(lock, [this, generation] { return m_impl->drainedGeneration >= generation; });
            return;
        }
        if (!m_impl->components) {
            return;
        }
        m_impl->stopping = true;
        components = std::move(m_impl->components);
    }
    if (m_impl->options.beforeStopDrain) {
        try {
            m_impl->options.beforeStopDrain();
        } catch (...) {
            WARNLOG("Platform 生命周期观察点异常，继续排空");
        }
    }
    Impl::Drain(*components);
    components.reset();
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->stopping = false;
    m_impl->drainedGeneration = generation;
    m_impl->condition.notify_all();
}

void PlatformApp::RunUntilAskedToQuit()
{
    while (IsRunning() && !brpc::IsAskedToQuit()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    Stop();
}

bool PlatformApp::IsRunning() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return bool(m_impl->components);
}

std::string PlatformApp::InstanceId() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->components) {
        return m_impl->components->instanceId;
    }
    return {};
}

std::uint64_t PlatformApp::LocalDispatchCount() const
{
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (m_impl->components) {
        return m_impl->components->localDispatches.load();
    }
    return 0;
}

}  // namespace dcp

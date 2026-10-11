#include "PlatformGeneration.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <stdexcept>
#include <utility>

#include <brpc/server.h>

#include "ControlRuntime.h"
#include "ExecutionRuntime.h"
#include "data/DataClient.h"
#include "data/DataProducerRpc.h"
#include "infra/identity/Uuid.h"
#include "infra/log/Log.h"
#include "node/DataResolverRpc.h"

namespace dcp {
PlatformGeneration::PlatformGeneration(const PlatformOptions& options)
    : m_options(options)
    , m_instanceId(GenerateUuidV4())
    , m_rpc(std::make_unique<brpc::Server>())
{
}

PlatformGeneration::~PlatformGeneration()
{
    if (m_drainThread.joinable()) {
        if (m_drainState != DrainState::kComplete) {
            ERRLOG("Platform 整代析构前收尾未完成，阻止销毁仍被借用的组件");
            std::_Exit(2);
        }
        m_drainThread.join();
    }
}

void PlatformGeneration::Prepare()
{
    data::ProducerDataOptions dataOptions;
    dataOptions.storage.directory = m_options.temporaryDataDirectory / m_instanceId;
    dataOptions.storage.maxTotalBytes = m_options.maxTemporaryDataBytes;
    dataOptions.storage.maxResultBytes = m_options.maxInputBytes;
    dataOptions.storage.minFreeBytes = m_options.results.minFreeBytes;
    m_dataStore = std::make_unique<data::ProducerDataStore>(m_instanceId, std::move(dataOptions));
    m_dataClient = std::make_shared<data::DataClient>(m_options.rpcEndpoint);
    m_dataRpc = std::make_unique<data::DataProducerRpc>(*m_dataStore, m_instanceId);
    if (m_rpc->AddService(m_dataRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("Platform通用数据服务注册失败");
    }
    if (HasExecution(m_options.role)) {
        m_execution = std::make_unique<ExecutionRuntime>(m_options, m_instanceId);
    }
    if (HasControl(m_options.role)) {
        HttpGatewayQueries queries;
        queries.data = [store = m_dataStore.get(), served = m_dataRpc.get(), client = m_dataClient.get()] {
            const auto stored = store->Snapshot();
            const auto serving = served->Snapshot();
            const auto fetched = client->Snapshot();
            return PlatformDataStatistics{stored.storage.usedBytes, stored.objects,          stored.leases,
                                          fetched.activeTransfers,  serving.serverTransfers, fetched.bytesRead,
                                          serving.bytesServed};
        };
        NodeExecutionService* localExecution = nullptr;
        if (m_options.role == PlatformRole::kCombined) {
            localExecution = &m_execution->Tasks();
        }
        m_control = std::make_unique<ControlRuntime>(
            m_options, m_instanceId, *m_dataStore, m_dataClient, std::move(queries), localExecution
        );
        m_control->RegisterServices(*m_rpc);
    }
    // 所有跨能力借用在开放 RPC、启动扫描和报告线程之前一次建立。
    if (m_options.role == PlatformRole::kCombined) {
        m_execution->BindControl(m_control->ExecutionPorts());
    } else if (m_options.role == PlatformRole::kExecution) {
        m_execution->BindRemoteControl(m_options);
    }
    if (m_execution) {
        m_execution->RegisterServices(*m_rpc);
    }
    data::DataResolverPort resolve;
    if (m_control) {
        resolve = m_control->DataResolver();
    } else {
        resolve = m_execution->RemoteDataResolver();
    }
    m_dataResolver = std::make_unique<data::DataResolverRpc>(m_instanceId, std::move(resolve), m_options.rpcEndpoint);
    if (m_rpc->AddService(m_dataResolver.get(), brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
        throw std::runtime_error("Platform数据登记解析服务注册失败");
    }
}

void PlatformGeneration::Start()
{
    Prepare();
    CheckStartStage(PlatformStartStage::kBindings);
    if (m_execution) {
        CheckStartStage(PlatformStartStage::kPluginDirectory);
        m_execution->StartPlugins();
        CheckStartStage(PlatformStartStage::kTaskService);
        m_execution->StartTasks();
    }
    CheckStartStage(PlatformStartStage::kControl);
    if (m_control) {
        m_control->Start();
    }
    CheckStartStage(PlatformStartStage::kRpc);
    brpc::ServerOptions rpcOptions;
    rpcOptions.num_threads = static_cast<int>(m_options.rpcThreads);
    if (m_rpc->Start(m_options.rpcEndpoint.c_str(), &rpcOptions) != 0) {
        throw std::runtime_error("Platform RPC endpoint 监听失败");
    }
    m_rpcStarted = true;
    if (m_execution) {
        m_execution->SetReady();
    }
    CheckStartStage(PlatformStartStage::kRegistration);
    if (m_execution) {
        m_execution->StartSession();
    }
    CheckStartStage(PlatformStartStage::kHttp);
    if (m_control) {
        m_control->StartHttp(m_options.httpPort);
    }
    CheckStartStage(PlatformStartStage::kReady);
    if (m_control) {
        m_control->SetReady();
    }
}

void PlatformGeneration::CheckStartStage(PlatformStartStage stage) const
{
    if (m_options.failStartStage && m_options.failStartStage(stage)) {
        throw std::runtime_error("Platform 启动阶段故障注入");
    }
}

void PlatformGeneration::CloseAdmissions()
{
    if (m_control) {
        m_control->CloseAdmissions();
    }
    if (m_execution) {
        m_execution->CloseAdmissions();
    }
}

bool PlatformGeneration::Drain()
{
    std::unique_lock<std::mutex> lock(m_drainMutex);
    if (!m_stopDeadline) {
        m_stopDeadline = std::chrono::steady_clock::now() + m_options.shutdownTimeout;
    }
    if (m_drainState == DrainState::kComplete) {
        return true;
    }
    if (m_drainState == DrainState::kIncomplete) {
        lock.unlock();
        m_drainThread.join();
        lock.lock();
        m_drainState = DrainState::kIdle;
    }
    if (m_drainState == DrainState::kIdle) {
        m_drainState = DrainState::kPending;
        try {
            m_drainThread = std::thread([this, deadline = *m_stopDeadline] {
                bool clean = false;
                try {
                    clean = DrainUntil(deadline);
                } catch (...) {
                    ERRLOG("Platform 整代收尾异常，保留资源供重试");
                }
                std::lock_guard<std::mutex> completedLock(m_drainMutex);
                m_drainState = clean ? DrainState::kComplete : DrainState::kIncomplete;
                m_drainCondition.notify_all();
            });
        } catch (...) {
            m_drainState = DrainState::kIdle;
            return false;
        }
    }
    m_drainCondition.wait_until(lock, *m_stopDeadline, [this] { return m_drainState != DrainState::kPending; });
    return m_drainState == DrainState::kComplete;
}

bool PlatformGeneration::DrainUntil(std::chrono::steady_clock::time_point deadline)
{
    // 本路径也处理准备和启动失败；只有整项能力构造完整后才会进入本对象。
    if (m_control) {
        m_control->CloseTasks();
    }
    if (m_dataClient) {
        m_dataClient->Close();
    }
    if (m_dataStore) {
        m_dataStore->Close();
    }
    if (m_execution) {
        m_execution->CloseInvocations();
    }
    CloseAdmissions();
    if (m_control) {
        m_control->DrainJobs();
    }
    if (m_execution && !m_execution->DrainTasks(deadline)) {
        ERRLOG("Platform实际执行未排空，保留状态监听与组件并拒绝重启");
        return false;
    }
    if (m_control && !m_control->WaitTasksDrained(deadline)) {
        ERRLOG("Platform控制端仍有未知执行或传输借用，保留状态监听和真实信用");
        return false;
    }
    // 在最终执行报告确认前保留 RPC；监听 Join 后仍须独立等待客户端及 HTTP 尾部。
    if (m_rpcStarted) {
        m_rpc->Stop(0);
        m_rpc->Join();
        m_rpcStarted = false;
    }
    if (m_execution && !m_execution->DrainControlProxy(deadline)) {
        ERRLOG("Platform 子调用代理尾部未在停止期限内排空，保留组件并拒绝重启");
        return false;
    }
    if (m_control) {
        m_control->JoinHttp();
    }
    const auto remaining =
        std::max(deadline - std::chrono::steady_clock::now(), std::chrono::steady_clock::duration::zero());
    if (m_dataClient && !m_dataClient->WaitDrained(std::chrono::duration_cast<std::chrono::milliseconds>(remaining))) {
        ERRLOG("Platform数据传输尾部未排空");
        return false;
    }
    if (m_execution) {
        m_execution->StopServices();
    }
    if (m_control) {
        m_control->StopServices();
    }
    return true;
}

const std::string& PlatformGeneration::InstanceId() const noexcept
{
    return m_instanceId;
}

std::uint64_t PlatformGeneration::LocalDispatchCount() const
{
    if (m_control) {
        return m_control->LocalDispatchCount();
    }
    return 0;
}

bool PlatformGeneration::IsNodeRegistered(const std::string& endpoint) const
{
    return m_control && m_control->IsNodeRegistered(endpoint);
}

std::size_t PlatformGeneration::PluginChannelCount() const
{
    if (m_execution) {
        return m_execution->PluginChannelCount();
    }
    return 0;
}

std::vector<execution_contract::ExecutionState> PlatformGeneration::ExecutionStates() const
{
    if (m_execution) {
        return m_execution->ExecutionStates();
    }
    return {};
}

TaskInvocationClient& PlatformGeneration::ChildProxy()
{
    if (!m_execution) {
        throw std::logic_error("当前节点没有子调用代理");
    }
    return m_execution->ChildProxy();
}
}  // namespace dcp

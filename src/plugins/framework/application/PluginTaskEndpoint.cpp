#include "PluginTaskEndpoint.h"

#include <utility>

#include <brpc/server.h>

#include "plugins/framework/delivery/PluginRuntimeRpc.h"
#include "plugins/framework/delivery/PluginTaskDelivery.h"
#include "plugins/framework/execution/PluginRuntime.h"

namespace dcp::plugin {
PluginTaskEndpoint::PluginTaskEndpoint(
    PluginRuntime& runtime, std::shared_ptr<TaskStream> streams, const PluginProcessOptions& options,
    std::shared_ptr<PluginShutdown> shutdown
)
    : m_listenEndpoint(options.listenEndpoint)
    , m_rpcThreads(options.rpcThreads)
{
    if (!options.platformEndpoint.empty()) {
        PluginTaskDeliveryOptions delivery;
        delivery.platformEndpoint = options.platformEndpoint;
        delivery.instanceId = runtime.InstanceId();
        delivery.maxLiveSessions = runtime.Advertisement().capabilities.maxLiveSessions;
        delivery.rpcTimeout = options.registrationTimeout;
        delivery.retryBackoff = options.registrationRetryBackoff;
        delivery.shutdown = std::move(shutdown);
        m_delivery = std::make_unique<PluginTaskDelivery>(runtime, std::move(streams), std::move(delivery));
    }
    m_rpc = std::make_unique<PluginRuntimeRpc>(runtime, m_delivery.get());
    m_server = std::make_unique<brpc::Server>();
}
PluginTaskEndpoint::~PluginTaskEndpoint() = default;

bool PluginTaskEndpoint::Start(std::string& error)
{
    if (m_state != State::kPrepared) {
        error = "本代插件任务服务只能启动一次";
        return false;
    }
    m_state = State::kStarting;
    if (!m_rpc->RegisterServices(*m_server)) {
        error = "向插件 Server 添加 v12 执行控制服务失败";
        return false;
    }
    brpc::ServerOptions server;
    server.idle_timeout_sec = -1;
    server.num_threads = static_cast<int>(m_rpcThreads);
    if (m_server->Start(m_listenEndpoint.c_str(), &server) != 0) {
        error = "插件监听启动失败：" + m_listenEndpoint;
        return false;
    }
    m_state = State::kListening;
    if (m_delivery && !m_delivery->Start()) {
        error = "插件结果确认线程启动失败";
        return false;
    }
    m_state = State::kReady;
    return true;
}
bool PluginTaskEndpoint::IsReady() const noexcept
{
    return m_state == State::kReady;
}
void PluginTaskEndpoint::CloseAdmission()
{
    if (m_delivery) {
        m_delivery->CloseAdmission();
    }
}
bool PluginTaskEndpoint::WaitDrained(std::chrono::milliseconds timeout)
{
    return !m_delivery || m_delivery->WaitDrained(timeout);
}
void PluginTaskEndpoint::StopServer()
{
    if (m_state == State::kListening || m_state == State::kReady) {
        m_server->Stop(0);
        m_server->Join();
    }
    m_state = State::kStopped;
}
}  // namespace dcp::plugin

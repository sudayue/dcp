/**
 * @file WorkerComponent.cpp
 * @brief Worker 组件实现
 */

#include "WorkerComponent.h"
#include <optional>

#include <memory>
#include <brpc/controller.h>

#include "plugin/PluginMetaStore.h"
#include "PluginRegService.h"
#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {

WorkerComponent::WorkerComponent()
    : m_registry(std::make_unique<ModelRegistry>())
    , m_metaStore(std::make_unique<PluginMetaStore>())
    , m_regService(std::make_unique<PluginRegService>(m_registry.get(), m_metaStore.get()))
{
}

WorkerComponent::~WorkerComponent() = default;

// ========== 查询 ==========

bool WorkerComponent::HasModel(const std::string& pluginId) const
{
    return m_registry->FindPort(pluginId).has_value();
}

std::vector<std::string> WorkerComponent::ListModels() const
{
    std::vector<std::string> result;
    for (const auto& route : m_registry->ListAll()) {
        result.push_back(route.pluginId);
    }
    return result;
}

std::vector<PluginMeta> WorkerComponent::ListModelMetas() const
{
    return m_metaStore->ListAll();
}

size_t WorkerComponent::GetModelCount() const
{
    return m_registry->Count();
}

std::optional<std::string> WorkerComponent::FindModelByFunction(const std::string& function) const
{
    return m_registry->FindModelByFunction(function);
}

std::optional<std::string> WorkerComponent::FindPluginIdById(int id) const
{
    return m_metaStore->FindPluginIdById(id);
}

// ========== PluginRuntime 接口 ==========

bool WorkerComponent::Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                               dcp::plugin::v1::PluginExecuteResponse* response)
{
    if (!request) {
        ERRLOG("WorkerComponent::Execute: null request");
        return false;
    }
    if (!response) {
        ERRLOG("WorkerComponent::Execute: null response");
        return false;
    }

    // 路由优先级：id ≥ 0 > plugin_id 非空 > 参数缺失错误
    std::string pluginId;
    if (request->id() >= 0) {
        auto found = FindPluginIdById(request->id());
        if (!found.has_value()) {
            response->set_code(kPluginErrorUnknownAlgorithm);
            response->set_message("no plugin found for id: " + std::to_string(request->id()));
            return false;
        }
        pluginId = *found;
    } else if (!request->plugin_id().empty()) {
        if (!HasModel(request->plugin_id())) {
            response->set_code(kPluginErrorUnknownAlgorithm);
            response->set_message("no plugin found for plugin_id: " + request->plugin_id());
            return false;
        }
        pluginId = request->plugin_id();
    } else {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("id/plugin_id required");
        return false;
    }

    return ExecuteByPluginId(pluginId, *request, response);
}

bool WorkerComponent::HasAlgorithm(const std::string& algorithm) const
{
    return m_registry->FindModelByFunction(algorithm).has_value();
}

std::vector<std::string> WorkerComponent::ListAlgorithms() const
{
    std::vector<std::string> result;
    for (const auto& route : m_registry->ListAll()) {
        result.insert(result.end(), route.functions.begin(), route.functions.end());
    }
    return result;
}

void WorkerComponent::StopAll()
{
    m_registry->Clear();
    std::lock_guard<bthread::Mutex> lock(m_channelMutex);
    m_channels.clear();
}

// ========== 内部执行 ==========

bool WorkerComponent::ExecuteByPluginId(const std::string& pluginId,
                                         const dcp::plugin::v1::PluginExecuteRequest& request,
                                         dcp::plugin::v1::PluginExecuteResponse* response)
{
    // ① 查找路由
    auto port = m_registry->FindPort(pluginId);
    if (!port.has_value()) {
        response->set_code(kPluginErrorUnknownAlgorithm);
        response->set_message("model not registered: " + pluginId);
        ERRLOG("WorkerComponent::Execute: model_id '%s' not found", pluginId.c_str());
        return false;
    }

    // ② 获取或创建 Channel
    auto entry = GetOrCreateChannel(*port);
    if (!entry || !entry->stub) {
        response->set_code(kPluginErrorTransportError);
        response->set_message("failed to create channel to port " + std::to_string(*port));
        return false;
    }

    // ③ 构造请求，保留原始 request_id 与超时
    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_algorithm(request.algorithm());
    execRequest.set_payload_json(request.payload_json());
    execRequest.set_plugin_id(pluginId);
    execRequest.set_request_id(request.request_id());
    execRequest.set_timeout_ms(request.timeout_ms() > 0 ? request.timeout_ms()
                                                        : static_cast<int32_t>(kDefaultPluginTimeoutMs));

    INFOLOG("WorkerComponent::Execute: plugin_id=%s function=%s payload_len=%zu",
            pluginId.c_str(), request.algorithm().c_str(), request.payload_json().size());

    // ④ 执行 RPC
    brpc::Controller cntl;
    cntl.set_timeout_ms(execRequest.timeout_ms());
    entry->stub->Execute(&cntl, &execRequest, response, nullptr);

    if (cntl.Failed()) {
        WARNLOG("WorkerComponent: RPC failed — model=%s function=%s port=%d error=%s",
                pluginId.c_str(), request.algorithm().c_str(), *port, cntl.ErrorText().c_str());
        response->set_code(kPluginErrorTransportError);
        response->set_message(std::string("RPC failed: ") + cntl.ErrorText());
        return false;
    }

    return true;
}

// ========== 插件管理服务访问 ==========

PluginRegService* WorkerComponent::GetRegService()
{
    return m_regService.get();
}

PluginMetaStore* WorkerComponent::GetMetaStore()
{
    return m_metaStore.get();
}

// ========== Channel 池 ==========

std::shared_ptr<WorkerComponent::ChannelEntry> WorkerComponent::GetOrCreateChannel(int port)
{
    std::lock_guard<bthread::Mutex> lock(m_channelMutex);

    auto it = m_channels.find(port);
    if (it != m_channels.end()) {
        return it->second;
    }

    // 新建 Channel
    auto entry = std::make_shared<ChannelEntry>();

    std::string endpoint = "127.0.0.1:" + std::to_string(port);

    brpc::ChannelOptions options;
    options.protocol = kPluginProtocol;
    options.connect_timeout_ms = 3000;
    options.timeout_ms = kDefaultPluginTimeoutMs;
    options.max_retry = 0;

    if (entry->channel.Init(endpoint.c_str(), &options) != 0) {
        ERRLOG("WorkerComponent: failed to init channel to %s", endpoint.c_str());
        return nullptr;
    }

    entry->stub = std::make_unique<dcp::plugin::v1::PluginRuntimeService_Stub>(&entry->channel);
    m_channels[port] = entry;

    INFOLOG("WorkerComponent: channel created to 127.0.0.1:%d", port);
    return entry;
}

}  // namespace dcp

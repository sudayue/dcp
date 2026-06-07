/**
 * @file PluginRegService.cpp
 * @brief Worker 侧插件注册服务实现
 */

#include "PluginRegService.h"

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/closure_guard.h>

#include <nlohmann/json.hpp>

#include "ModelRegistry.h"
#include "plugin/PluginMetaStore.h"
#include "plugin/PluginConstants.h"
#include "plugin/PluginMainHelper.h"
#include "plugin_runtime.pb.h"
#include "utils/log.h"

namespace dcp {

PluginRegService::PluginRegService(ModelRegistry* registry, PluginMetaStore* metaStore)
    : m_registry(registry), m_metaStore(metaStore) {}

void PluginRegService::SetBenchmarkCatalogs(const std::vector<BenchmarkCatalog>* catalogs)
{
    m_catalogs = catalogs;
}

int PluginRegService::MatchCatalogId(const std::string& modelInfoJson) const
{
    if (!m_catalogs) return -1;

    nlohmann::json zipJson;
    try {
        zipJson = nlohmann::json::parse(modelInfoJson);
    } catch (const std::exception&) {
        return -1;
    }

    std::string zipName = zipJson.value("name", "");
    std::string zipModelVersion = zipJson.value("model_version", zipJson.value("version", ""));
    std::string zipFunctionType = zipJson.value("function_type", "");
    std::string zipTheory;
    if (zipJson.contains("theory")) {
        if (zipJson["theory"].is_array() && !zipJson["theory"].empty())
            zipTheory = zipJson["theory"][0].get<std::string>();
        else if (zipJson["theory"].is_string())
            zipTheory = zipJson["theory"].get<std::string>();
    }
    std::string zipInstitution = zipJson.value("institution", "");
    std::string zipOs = zipJson.value("operating_system", "");

    for (const auto& catalog : *m_catalogs) {
        for (const auto& model : catalog.models) {
            if (model.id < 0) continue;
            if (model.name == zipName &&
                model.modelVersion == zipModelVersion &&
                model.functionType == zipFunctionType &&
                model.theory == zipTheory &&
                model.institution == zipInstitution &&
                model.operatingSystem == zipOs) {
                return model.id;
            }
        }
    }
    return -1;
}

void PluginRegService::RegisterModel(google::protobuf::RpcController* cntl,
                                     const dcp::standalone::v1::RegisterModelRequest* request,
                                     dcp::standalone::v1::RegisterModelResponse* response,
                                     google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);

    if (!request) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("null request");
        return;
    }

    const std::string& pluginId = request->plugin_id();
    if (pluginId.empty()) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("plugin_id is required");
        return;
    }

    int port = request->port();
    if (port <= 0 || port > 65535) {
        WARNLOG("PluginRegService: invalid port %d from plugin_id=%s", port, pluginId.c_str());
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("invalid port");
        return;
    }

    // 反连插件做 Handshake 验证
    if (!VerifyPlugin(port, *request)) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("handshake verification failed");
        return;
    }

    // 提取 functions 列表
    std::vector<std::string> functions;
    functions.reserve(request->functions_size());
    for (const auto& f : request->functions()) {
        functions.push_back(f);
    }

    // 注册到路由表
    if (!m_registry->Register(pluginId, port, functions)) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("plugin_id already registered");
        return;
    }

    // 用 catalog 匹配 id（PluginHost 侧无 catalog，Worker 侧做匹配）
    int catalogId = request->id();
    if (catalogId < 0 && !request->model_info_json().empty()) {
        catalogId = MatchCatalogId(request->model_info_json());
    }

    // 注册元数据到 PluginMetaStore（如果有 model_info_json）
    if (m_metaStore && !request->model_info_json().empty()) {
        m_metaStore->Register(pluginId, catalogId, request->model_info_json());
    }

    response->set_code(0);
    response->set_message("ok");
    INFOLOG("PluginRegService: model registered — plugin_id=%s id=%d port=%d functions=%zu",
            pluginId.c_str(), catalogId, port, functions.size());
}

void PluginRegService::UnregisterModel(google::protobuf::RpcController* /*cntl*/,
                                       const dcp::standalone::v1::UnregisterModelRequest* request,
                                       dcp::standalone::v1::UnregisterModelResponse* response,
                                       google::protobuf::Closure* done)
{
    brpc::ClosureGuard doneGuard(done);

    if (!request) {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("null request");
        return;
    }

    if (m_registry->Unregister(request->plugin_id())) {
        // 同步清理元数据
        if (m_metaStore) {
            m_metaStore->Unregister(request->plugin_id());
        }
        response->set_code(0);
        response->set_message("ok");
    } else {
        response->set_code(kPluginErrorRegistrationFailure);
        response->set_message("plugin_id not found");
    }
}

bool PluginRegService::VerifyPlugin(int port, const dcp::standalone::v1::RegisterModelRequest& /*request*/)
{
    // 构建临时 Channel 到插件
    std::string endpoint = "127.0.0.1:" + std::to_string(port);

    brpc::Channel channel;
    brpc::ChannelOptions options;
    options.protocol = kPluginProtocol;
    options.connect_timeout_ms = kPluginConnectTimeoutMs;
    options.timeout_ms = kPluginConnectTimeoutMs;
    options.max_retry = 0;

    if (channel.Init(endpoint.c_str(), &options) != 0) {
        ERRLOG("PluginRegService: failed to init channel to %s for handshake", endpoint.c_str());
        return false;
    }

    dcp::plugin::v1::PluginRuntimeService_Stub stub(&channel);

    // 轮询 Handshake（插件可能刚启动，稍等片刻）
    for (int attempt = 0; attempt < 10; ++attempt) {
        if (DoHandshakeRpc(stub, kPluginProtocolVersion, 2000)) {
            return true;  // Handshake 成功
        }
    }

    ERRLOG("PluginRegService: handshake failed for %s after retries", endpoint.c_str());
    return false;
}

}  // namespace dcp

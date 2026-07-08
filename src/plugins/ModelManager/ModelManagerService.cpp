/**
 * @file ModelManagerService.cpp
 * @brief ModelManager 的 PluginRuntimeService 实现
 */

#include "ModelManagerService.h"

#include <cstdlib>
#include <cstring>

#include <brpc/closure_guard.h>

#include "plugins/PluginConstants.h"
#include "Log/Log.h"

namespace dcp {

namespace {

std::string SafeStr(const char* s)
{
    return s ? std::string(s) : std::string();
}

}  // namespace

ModelManagerService::ModelManagerService(void* loaderHandle,
                                         const LoaderModelInfo& info,
                                         ModelLoaderExecuteFn executeFn,
                                         ModelLoaderDestroyFn destroyFn)
    : m_loaderHandle(loaderHandle)
    , m_executeFn(executeFn)
    , m_destroyFn(destroyFn)
    , m_pluginId(SafeStr(info.pluginId))
    , m_pluginVersion(SafeStr(info.pluginVersion))
    , m_modelInfoJson(SafeStr(info.modelInfoJson))
    , m_catalogId(info.catalogId)
{
    for (int i = 0; i < info.algorithmCount; ++i) {
        if (info.algorithms && info.algorithms[i]) {
            m_algorithms.push_back(info.algorithms[i]);
        }
    }
}

ModelManagerService::~ModelManagerService()
{
    if (m_destroyFn && m_loaderHandle) {
        m_destroyFn(m_loaderHandle);
        m_loaderHandle = nullptr;
    }
}

void ModelManagerService::Handshake(google::protobuf::RpcController* controller,
                                    const dcp::plugin::v1::PluginHandshakeRequest* request,
                                    dcp::plugin::v1::PluginHandshakeResponse* response,
                                    google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (request->protocol_version() != 2) {
        response->set_code(kPluginErrorProtocolMismatch);
        response->set_message("protocol version mismatch: got " +
                              std::to_string(request->protocol_version()) +
                              ", expected " + std::to_string(2));
        return;
    }

    response->set_code(kPluginErrorOk);
    response->set_protocol_version(2);
    response->set_plugin_id(m_pluginId);
    response->set_plugin_version(m_pluginVersion);
    for (const auto& algo : m_algorithms) {
        response->add_algorithms(algo);
    }
}

void ModelManagerService::Execute(google::protobuf::RpcController* controller,
                                  const dcp::plugin::v1::PluginExecuteRequest* request,
                                  dcp::plugin::v1::PluginExecuteResponse* response,
                                  google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    std::string effectiveAlgorithm = request->algorithm();
    if (effectiveAlgorithm.empty() && !m_algorithms.empty()) {
        effectiveAlgorithm = m_algorithms[0];
    }

    INFOLOG("ModelManagerService::Execute: request_id=%s plugin_id=%s algorithm=%s (effective=%s)",
            request->request_id().c_str(), request->plugin_id().c_str(),
            request->algorithm().c_str(), effectiveAlgorithm.c_str());

    bool algoValid = false;
    for (const auto& algo : m_algorithms) {
        if (algo == effectiveAlgorithm) {
            algoValid = true;
            break;
        }
    }
    if (!algoValid) {
        response->set_code(kPluginErrorUnknownAlgorithm);
        response->set_message("unknown algorithm: " + effectiveAlgorithm);
        return;
    }

    if (request->payload_json().empty()) {
        response->set_code(kPluginErrorMissingParam);
        response->set_message("payload_json is required");
        return;
    }

    INFOLOG("[ModelManager] Execute: algorithm=%s request_id=%s payload_len=%zu",
            effectiveAlgorithm.c_str(), request->request_id().c_str(),
            request->payload_json().size());

    char* rawOutput = nullptr;
    int rc = m_executeFn(m_loaderHandle, request->payload_json().c_str(), &rawOutput);
    if (rc != 0) {
        response->set_code(kPluginErrorAlgorithmRuntime);
        response->set_message("algorithm returned error code " + std::to_string(rc));
        if (rawOutput) free(rawOutput);
        return;
    }

    response->set_code(kPluginErrorOk);
    response->set_message("ok");
    if (rawOutput) {
        response->mutable_result()->set_result(rawOutput);
        free(rawOutput);
    }

    INFOLOG("[ModelManager] Execute succeeded: algorithm=%s",
            effectiveAlgorithm.c_str());
}

void ModelManagerService::HealthCheck(google::protobuf::RpcController* controller,
                                      const dcp::plugin::v1::PluginHealthCheckRequest* request,
                                      dcp::plugin::v1::PluginHealthCheckResponse* response,
                                      google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard guard(done);

    response->set_code(kPluginErrorOk);
}

}  // namespace dcp

/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现
 */

#include "WorkerServiceImpl.h"
#include "WorkerComponent.h"

#include <brpc/closure_guard.h>

#include "plugins/PluginConstants.h"
#include "Log/Log.h"

namespace dcp {

WorkerServiceImpl::WorkerServiceImpl(WorkerComponent* workerComponent) : m_workerComponent(workerComponent)
{
    INFOLOG("Created");
}

WorkerServiceImpl::~WorkerServiceImpl() = default;

void WorkerServiceImpl::ExecuteJob(google::protobuf::RpcController* controller,
                                   const dcp::v1::ExecuteJobRequest* request, dcp::v1::ExecuteJobResponse* response,
                                   google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (m_workerComponent == nullptr) {
        ERRLOG("WorkerComponent not initialized");
        response->set_code(kPluginErrorInternal);
        response->set_message("worker component not initialized");
        return;
    }

    const std::string& algorithm = request->algorithm();

    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_request_id(request->job_id());
    execRequest.set_algorithm(algorithm);
    execRequest.set_payload_json(request->payload_json());

    switch (request->route_target_case()) {
        case dcp::v1::ExecuteJobRequest::kPluginId:
            execRequest.set_plugin_id(request->plugin_id());
            break;
        case dcp::v1::ExecuteJobRequest::kId:
            execRequest.set_id(request->id());
            break;
        case dcp::v1::ExecuteJobRequest::ROUTE_TARGET_NOT_SET:
            response->set_code(kPluginErrorMissingParam);
            response->set_message("缺少插件路由目标");
            return;
    }

    INFOLOG("job=%s plugin_id=%s algorithm=%s", request->job_id().c_str(), request->plugin_id().c_str(),
            algorithm.c_str());

    dcp::plugin::v1::PluginExecuteResponse execResponse;
    if (!m_workerComponent->Execute(&execRequest, &execResponse)) {
        ERRLOG("Plugin transport failed: algorithm=%s, msg=%s", algorithm.c_str(), execResponse.message().c_str());
        response->set_code(execResponse.code() == 0 ? 500 : execResponse.code());
        response->set_message(execResponse.message().empty() ? "plugin runtime unavailable" : execResponse.message());
        return;
    }

    if (execResponse.code() != 0) {
        ERRLOG("Plugin returned business error: algorithm=%s, code=%d, msg=%s", algorithm.c_str(), execResponse.code(),
               execResponse.message().c_str());
        response->set_code(execResponse.code());
        response->set_message(execResponse.message());
        return;
    }

    response->mutable_result()->CopyFrom(execResponse.result());
    response->set_code(0);
    response->set_message(execResponse.message().empty() ? "ok" : execResponse.message());
}

void WorkerServiceImpl::GetPluginsInfo(google::protobuf::RpcController* controller,
                                       const dcp::v1::GetPluginsInfoRequest* /*request*/,
                                       dcp::v1::GetPluginsInfoResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard guard(done);

    auto plugins = m_workerComponent->GetPluginsInfo();
    for (auto& pluginInfo : plugins) {
        *response->add_plugins() = std::move(pluginInfo);
    }
    response->set_code(0);
    response->set_message("ok");
}

}  // namespace dcp

/**
 * @file WorkerServiceImpl.cpp
 * @brief Worker 端 RPC 服务实现文件
 *
 * 实现 WorkerService 接口，处理 Master 下发的作业执行请求。
 * ExecuteJob 将 ExecuteJobRequest 透传到 PluginExecuteRequest，
 * 调用 PluginRuntime::Execute 后将结果打包到 ExecuteJobResponse。
 */

#include "WorkerServiceImpl.h"

#include <brpc/closure_guard.h>

#include "plugin/PluginConstants.h"
#include "utils/log.h"

namespace dcp {

WorkerServiceImpl::WorkerServiceImpl(PluginRuntime* pluginRuntime)
    : m_pluginRuntime(pluginRuntime) {
    INFOLOG("WorkerServiceImpl created");
}

WorkerServiceImpl::~WorkerServiceImpl() = default;

void WorkerServiceImpl::ExecuteJob(google::protobuf::RpcController* controller,
                                   const dcp::v1::ExecuteJobRequest* request,
                                   dcp::v1::ExecuteJobResponse* response,
                                   google::protobuf::Closure* done) {
    (void)controller;
    brpc::ClosureGuard guard(done);

    if (m_pluginRuntime == nullptr) {
        ERRLOG("PluginRuntime not initialized");
        response->set_code(kPluginErrorInternal);
        response->set_message("plugin runtime not initialized");
        return;
    }

    const std::string& algorithm = request->algorithm();

    dcp::plugin::v1::PluginExecuteRequest execRequest;
    execRequest.set_request_id(request->job_id());
    execRequest.set_algorithm(algorithm);
    execRequest.set_payload_json(request->payload_json());
    execRequest.set_plugin_id(request->plugin_id());

    INFOLOG("WorkerServiceImpl::ExecuteJob: job=%s plugin_id=%s algorithm=%s",
            request->job_id().c_str(), request->plugin_id().c_str(), algorithm.c_str());

    dcp::plugin::v1::PluginExecuteResponse execResponse;
    if (!m_pluginRuntime->Execute(&execRequest, &execResponse)) {
        ERRLOG("Plugin transport failed: algorithm=%s, msg=%s",
               algorithm.c_str(), execResponse.message().c_str());
        response->set_code(execResponse.code() == 0 ? 500 : execResponse.code());
        response->set_message(execResponse.message().empty() ? "plugin runtime unavailable" : execResponse.message());
        return;
    }

    if (execResponse.code() != 0) {
        ERRLOG("Plugin returned business error: algorithm=%s, code=%d, msg=%s",
               algorithm.c_str(), execResponse.code(), execResponse.message().c_str());
        response->set_code(execResponse.code());
        response->set_message(execResponse.message());
        return;
    }

    response->mutable_result()->CopyFrom(execResponse.result());
    response->set_code(0);
    response->set_message(execResponse.message().empty() ? "ok" : execResponse.message());
}

}  // namespace dcp

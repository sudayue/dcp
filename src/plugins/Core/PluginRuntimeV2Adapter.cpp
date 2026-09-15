/**
 * @file PluginRuntimeV2Adapter.cpp
 * @brief Plugin Runtime v2 RPC Adapter 实现
 */

#include "PluginRuntimeV2Adapter.h"

#include <utility>

#include <brpc/closure_guard.h>

#include "PluginRuntime.h"

namespace dcp::plugin {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

dcp::common::v2::Plugin::Type ToProtoType(PluginType type) noexcept
{
    switch (type) {
        case PluginType::kModel:
            return dcp::common::v2::Plugin::MODEL;
        case PluginType::kHost:
            return dcp::common::v2::Plugin::HOST;
    }
    return dcp::common::v2::Plugin::UNSPECIFIED;
}

dcp::plugin::v2::PluginCalculateResponse::ErrorCode ToProtoErrorCode(ExecutionCode code) noexcept
{
    using ProtoResponse = dcp::plugin::v2::PluginCalculateResponse;
    switch (code) {
        case ExecutionCode::kSucceeded:
            return ProtoResponse::UNSPECIFIED;
        case ExecutionCode::kInstanceMismatch:
            return ProtoResponse::INSTANCE_MISMATCH;
        case ExecutionCode::kInvalidArgument:
            return ProtoResponse::INVALID_ARGUMENT;
        case ExecutionCode::kNotFound:
            return ProtoResponse::NOT_FOUND;
        case ExecutionCode::kUnavailable:
            return ProtoResponse::UNAVAILABLE;
        case ExecutionCode::kExecutionFailed:
            return ProtoResponse::EXECUTION_FAILED;
        case ExecutionCode::kTimeout:
            return ProtoResponse::TIMEOUT;
        case ExecutionCode::kTransportFailure:
        case ExecutionCode::kInternal:
            return ProtoResponse::INTERNAL_ERROR;
    }
    return ProtoResponse::INTERNAL_ERROR;
}

}  // namespace

PluginRuntimeV2Adapter::PluginRuntimeV2Adapter(PluginRuntime& runtime) noexcept : m_runtime(runtime) {}

void PluginRuntimeV2Adapter::Probe(google::protobuf::RpcController* controller,
                                   const dcp::plugin::v2::ProbeRequest* request,
                                   dcp::plugin::v2::ProbeResponse* response, google::protobuf::Closure* done)
{
    (void)controller;
    (void)request;
    brpc::ClosureGuard doneGuard(done);

    const auto& identity = m_runtime.Identity();
    auto* plugin = response->mutable_plugin();
    plugin->set_id(identity.key.id);
    plugin->set_type(ToProtoType(identity.key.type));
    plugin->set_subtype(identity.key.subtype);
    plugin->set_name(identity.name);
    response->set_instance_id(m_runtime.InstanceId());
}

void PluginRuntimeV2Adapter::Calculate(google::protobuf::RpcController* controller,
                                       const dcp::plugin::v2::PluginCalculateRequest* request,
                                       dcp::plugin::v2::PluginCalculateResponse* response,
                                       google::protobuf::Closure* done)
{
    (void)controller;
    brpc::ClosureGuard doneGuard(done);

    if (request == nullptr || request->expected_instance_id().empty() ||
        request->expected_instance_id() != m_runtime.InstanceId()) {
        response->set_success(false);
        response->set_error_code(dcp::plugin::v2::PluginCalculateResponse::INSTANCE_MISMATCH);
        response->set_message("Plugin 执行实例失配");
        return;
    }
    const ExecutionOutcome result = m_runtime.Calculate(request->data());
    response->set_success(result.IsSucceeded());
    response->set_error_code(ToProtoErrorCode(result.Code()));
    response->set_data(result.ResultJson());
    response->set_message(result.Message());
}

}  // namespace dcp::plugin

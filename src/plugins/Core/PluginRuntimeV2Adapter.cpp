/**
 * @file PluginRuntimeV2Adapter.cpp
 * @brief Plugin Runtime v2 RPC Adapter 实现
 */

#include "PluginRuntimeV2Adapter.h"

#include <exception>
#include <memory>
#include <utility>

#include <brpc/closure_guard.h>

#include "PluginRuntime.h"

namespace dcp::plugin {
namespace {

using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

/** @brief 延续原 RPC 的回包责任，完成后不再访问框架拥有的对象 */
struct Reply
{
    google::protobuf::RpcController* controller;
    dcp::plugin::v2::PluginCalculateResponse* response;
    google::protobuf::Closure* done = nullptr;

    ~Reply() { brpc::ClosureGuard guard(done); }
    void Complete(const ExecutionOutcome& result);
};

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

void Reply::Complete(const ExecutionOutcome& result)
{
    brpc::ClosureGuard guard(std::exchange(done, nullptr));
    try {
        response->set_success(result.IsSucceeded());
        response->set_error_code(ToProtoErrorCode(result.Code()));
        response->set_data(result.ResultJson());
        response->set_message(result.Message());
    } catch (...) {
        if (controller) {
            controller->SetFailed("无法写入计算响应");
        }
    }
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
    brpc::ClosureGuard doneGuard(done);

    if (request == nullptr || request->expected_instance_id().empty() ||
        request->expected_instance_id() != m_runtime.InstanceId()) {
        response->set_success(false);
        response->set_error_code(dcp::plugin::v2::PluginCalculateResponse::INSTANCE_MISMATCH);
        response->set_message("Plugin 执行实例失配");
        return;
    }
    std::shared_ptr<Reply> reply;
    try {
        reply = std::make_shared<Reply>();
        reply->controller = controller;
        reply->response = response;
        reply->done = doneGuard.release();
        m_runtime.CalculateAsync(request->data(), [reply](ExecutionOutcome result) { reply->Complete(result); });
    } catch (const std::exception& error) {
        const auto failure =
            ExecutionOutcome::Failed(ExecutionCode::kInternal, "无法发起计算：" + std::string(error.what()));
        if (reply) {
            reply->Complete(failure);
        } else {
            response->set_success(false);
            response->set_error_code(dcp::plugin::v2::PluginCalculateResponse::INTERNAL_ERROR);
            response->set_message(failure.Message());
        }
    }
}

}  // namespace dcp::plugin

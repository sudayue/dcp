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
    PluginCalculateResult result = m_runtime.Calculate(request->data());
    response->set_success(result.status == PluginCalculateStatus::kSuccess);
    response->set_data(std::move(result.data));
    response->set_message(std::move(result.message));
}

}  // namespace dcp::plugin

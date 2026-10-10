/** @brief 只读插件实例探测工具；不参与调度、重试或插件启动。 */
#include <iostream>
#include <stdexcept>
#include <string>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <nlohmann/json.hpp>

#include "infra/identity/Uuid.h"
#include "infra/net/Endpoint.h"
#include "plugin_runtime_v6.pb.h"
#include "transport/ExecutionV6Codec.h"

int main(int argc, char** argv)
{
    try {
        if (argc != 2) {
            throw std::invalid_argument("用法：dcp_plugin_probe <固定 endpoint>");
        }
        dcp::net::RequireFixed("endpoint", argv[1]);
        brpc::ChannelOptions options;
        options.timeout_ms = 500;
        options.connect_timeout_ms = 200;
        options.max_retry = 0;
        brpc::Channel channel;
        if (channel.Init(argv[1], &options) != 0) {
            throw std::runtime_error("插件探测 Channel 初始化失败");
        }
        dcp::plugin::v6::PluginRuntimeService_Stub stub(&channel);
        dcp::plugin::v6::ProbeRequest request;
        dcp::plugin::v6::ProbeResponse response;
        brpc::Controller controller;
        request.set_protocol_version(dcp::protocol::v6::kExecutionProtocolVersion);
        stub.Probe(&controller, &request, &response, nullptr);
        std::string error;
        const auto advertisement = dcp::protocol::v6::ReadAdvertisement(response.plugin(), error);
        if (controller.Failed() || response.protocol_version() != dcp::protocol::v6::kExecutionProtocolVersion ||
            !advertisement || !dcp::IsValidUuid(response.instance_id())) {
            throw std::runtime_error("插件探测失败：" + controller.ErrorText() + error);
        }
        const auto& descriptor = advertisement->definition;
        nlohmann::json operations = nlohmann::json::array();
        const auto schema = [](const dcp::PayloadSchema& value) {
            return nlohmann::json{
                {"id", value.id},
                {"version", value.version},
                {"encoding", value.encoding == dcp::execution_contract::PayloadEncoding::kJson ? "json" : "protobuf"}
            };
        };
        for (const auto& operation : descriptor.operations) {
            operations.push_back(
                {{"name", operation.name},
                 {"kind", operation.kind == dcp::PluginOperationKind::kWorkflow ? "Workflow" : "Compute"},
                 {"visibility", operation.visibility == dcp::PluginOperationVisibility::kPublic ? "Public" : "Internal"
                 },
                 {"input", schema(operation.input)},
                 {"output", schema(operation.output)}}
            );
        }
        nlohmann::json enabled = nlohmann::json::array();
        for (const auto& capability : advertisement->enabledOperations) {
            enabled.push_back(
                {{"operation", capability.operation},
                 {"max_input_bytes", capability.maxInputBytes},
                 {"max_result_bytes", capability.maxResultBytes}}
            );
        }
        std::cout << nlohmann::json{{"plugin_id", descriptor.release.pluginId},
                                    {"version", descriptor.release.version},
                                    {"package_digest", descriptor.release.packageDigest},
                                    {"source",
                                     descriptor.metadata.source == dcp::PluginSource::kBuiltin ? "builtin" : "external"},
                                    {"max_live_sessions", advertisement->maxLiveSessions},
                                    {"operations", std::move(operations)},
                                    {"enabled_operations", std::move(enabled)},
                                    {"instance_id", response.instance_id()},
                                    {"instance_name", response.instance_name()},
                                    {"running", response.running()},
                                    {"queued", response.queued()},
                                    {"queued_bytes", response.queued_bytes()},
                                    {"rejected_inputs", response.rejected_inputs()},
                                    {"rejected_results", response.rejected_results()},
                                    {"timed_out_running", response.timed_out_running()},
                                    {"recent_error", response.recent_error()},
                                    {"stopping", response.stopping()},
                                    {"activity", response.activity()},
                                    {"live_sessions", response.live_sessions()},
                                    {"retained_input_bytes", response.retained_input_bytes()},
                                    {"waiting", response.waiting()},
                                    {"resume_queued", response.resume_queued()},
                                    {"outbound_rpc_tails", response.outbound_rpc_tails()},
                                    {"data", {{"stored_bytes", response.data_stored_bytes()}, {"objects", response.data_objects()},
                                        {"leases", response.data_leases()}, {"client_transfers", response.data_client_transfers()},
                                        {"server_transfers", response.data_server_transfers()}}},
                                    {"execution", {{"accepted", response.execution_accepted()}, {"returned", response.execution_returned()},
                                        {"drained", response.execution_drained()}, {"unknown_exits", response.unknown_execution_exits()}}},
                                    {"limits", {{"max_running", descriptor.limits.maxRunning}, {"max_queued", descriptor.limits.maxQueued},
                                        {"max_queued_bytes", descriptor.limits.maxQueuedBytes}, {"max_input_bytes", descriptor.limits.maxInputBytes},
                                        {"max_result_bytes", descriptor.limits.maxResultBytes}}}}
                         .dump()
                  << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "错误：" << error.what() << '\n';
        return 1;
    }
}

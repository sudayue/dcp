/** @brief 只读插件实例探测工具；不参与调度、重试或插件启动。 */
#include <iostream>
#include <stdexcept>
#include <string>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <nlohmann/json.hpp>

#include "Identity/Uuid.h"
#include "Net/Endpoint.h"
#include "Protocol/ExecutionV4Codec.h"
#include "plugin_runtime_v4.pb.h"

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
        dcp::plugin::v4::PluginRuntimeService_Stub stub(&channel);
        dcp::plugin::v4::ProbeRequest request;
        dcp::plugin::v4::ProbeResponse response;
        brpc::Controller controller;
        request.set_protocol_version(dcp::protocol::v4::kExecutionProtocolVersion);
        stub.Probe(&controller, &request, &response, nullptr);
        std::string error;
        const auto advertisement = dcp::protocol::v4::ReadAdvertisement(response.plugin(), error);
        if (controller.Failed() || response.protocol_version() != dcp::protocol::v4::kExecutionProtocolVersion ||
            !advertisement || !dcp::IsValidUuid(response.instance_id())) {
            throw std::runtime_error("插件探测失败：" + controller.ErrorText() + error);
        }
        const auto& descriptor = advertisement->definition;
        nlohmann::json enabled = nlohmann::json::array();
        for (const auto& capability : advertisement->enabledOperations) {
            enabled.push_back(
                {{"operation", capability.operation},
                 {"max_input_bytes", capability.maxInputBytes},
                 {"max_result_bytes", capability.maxResultBytes}}
            );
        }
        std::cout << nlohmann::json{{"plugin_id", descriptor.pluginId},
                                    {"version", descriptor.version},
                                    {"package_digest", descriptor.packageDigest},
                                    {"source",
                                     descriptor.source == dcp::PluginSource::kBuiltin ? "builtin" : "external"},
                                    {"max_live_sessions", advertisement->maxLiveSessions},
                                    {"enabled_operations", std::move(enabled)},
                                    {"instance_id", response.instance_id()},
                                    {"instance_name", response.instance_name()},
                                    {"running", response.running()},
                                    {"queued", response.queued()},
                                    {"queued_bytes", response.queued_bytes()},
                                    {"rejected_inputs", response.rejected_inputs()},
                                    {"rejected_results", response.rejected_results()},
                                    {"timed_out_running", response.timed_out_running()},
                                    {"recent_error", response.recent_error()}}
                         .dump()
                  << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "错误：" << error.what() << '\n';
        return 1;
    }
}

/** @brief 仅用于 M1 验收的独立插件进程；复用正式宿主、Call 和执行运行时。 */
#include <array>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <nlohmann/json.hpp>
#include <unistd.h>

#include "contracts/PluginContract.h"
#include "dcp/ProtocolVersion.h"
#include "infra/config/YamlReader.h"
#include "infra/identity/Uuid.h"
#include "node_execution.pb.h"
#include "plugins/framework/api/Plugin.h"
#include "plugins/framework/api/PluginCaller.h"
#include "plugins/framework/application/HostProcessExitGuard.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "task_execution.pb.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskExecution.h"
#include "transport/TaskInvocationClient.h"

namespace {
using dcp::execution_contract::ExecutionSuccess;
using Json = nlohmann::json;
using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionOutcome;
using dcp::execution_contract::PayloadEncoding;

int VerifyRejection(const dcp::YamlReader& reader)
{
    const bool duplicate = reader.GetOr<bool>("verify_duplicate", false);
    const auto saved = Json::parse(reader.Get<std::string>("scope_json"));
    const std::string taskId = duplicate ? saved.at("task").get<std::string>() : dcp::GenerateUuidV4();
    const auto nodeEndpoint = reader.Get<std::string>("node_endpoint");
    const auto nodeIdentity = [](const std::string& endpoint) {
        brpc::Channel channel;
        if (channel.Init(endpoint.c_str(), nullptr) != 0) {
            throw std::runtime_error("节点探测通道失败");
        }
        dcp::node::NodeExecutionService_Stub stub(&channel);
        dcp::node::WorkerProbeRequest request;
        request.set_protocol_version(dcp::protocol::kRpcVersion);
        dcp::node::WorkerProbeResponse response;
        brpc::Controller controller;
        stub.WorkerProbe(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            throw std::runtime_error("节点探测失败");
        }
        return response.instance_id();
    };
    dcp::BoundExecution invocation;
    invocation.assignment.selection.release = {reader.Get<std::string>("plugin_id"), "1.0.0"};
    invocation.assignment.requestId = duplicate ? saved.at("request_id").get<std::string>() : dcp::GenerateUuidV4();
    invocation.assignment.selection.operation = "double";
    invocation.assignment.selectedOutputEncoding = PayloadEncoding::kJson;
    invocation.input = dcp::payload::Payload(duplicate ? saved.at("input").dump() : "1");

    invocation.assignment.binding.taskId = taskId;
    invocation.assignment.binding.rootTaskId = saved.at("root");
    invocation.assignment.binding.pluginInstanceId = saved.at("plugin").get<std::string>();
    invocation.assignment.binding.nodeInstanceId = nodeIdentity(nodeEndpoint);
    invocation.assignment.binding.controlInstanceId = dcp::GenerateUuidV4();

    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.timeout_ms = 2000;
    options.max_retry = 0;
    const auto metadata = invocation.assignment;
    brpc::Channel channel;
    if (channel.Init(nodeEndpoint.c_str(), &options) != 0) {
        throw std::runtime_error("拒绝测试无法连接正式节点");
    }
    dcp::task::TaskAssignment publish;

    dcp::protocol::WriteAssignment(metadata, invocation.deadline, &publish);
    dcp::task::BoundTaskResponse published;
    brpc::Controller publication;
    publication.set_max_retry(0);
    dcp::node::NodeExecutionService_Stub node(&channel);
    node.PublishTask(&publication, &publish, &published, nullptr);
    const bool nodeRejected = !publication.Failed() && published.has_error();
    dcp::task::TaskReference request;
    request.set_task_id(metadata.binding.taskId);
    request.set_plugin_instance_id(metadata.binding.pluginInstanceId);
    request.set_expected_node_instance_id(metadata.binding.nodeInstanceId);
    dcp::task::BoundTaskResponse response;
    brpc::Controller execution;
    execution.set_max_retry(0);
    dcp::task::PluginTaskService_Stub taskControl(&channel);
    taskControl.ClaimExecution(&execution, &request, &response, nullptr);
    const bool pluginRejected = !execution.Failed() && response.has_error();
    if (duplicate) {
        std::cout
            << Json{{"duplicate_publish_rejected", nodeRejected}, {"duplicate_execution_authorization_rejected", pluginRejected}}
                   .dump()
            << '\n';
        return nodeRejected && pluginRejected ? 0 : 1;
    }
    const auto root = Json::parse(reader.Get<std::string>("workflow_scope_json"));
    const auto workflowNodeId = nodeIdentity(reader.Get<std::string>("workflow_node_endpoint"));
    dcp::TaskInvocationClient client(
        reader.Get<std::string>("workflow_node_endpoint"), dcp::plugin::BindPluginTaskRpc(),
        root.at("plugin").get<std::string>()
    );
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-m1-rejection-" + dcp::GenerateUuidV4());
    dcp::storage::FileStoreOptions files;
    files.directory = directory;
    files.minFreeSize = 0;
    auto store = std::make_shared<dcp::storage::FileStore>(files);
    auto streams = std::make_unique<dcp::TaskStream>(dcp::TaskStreamOptions{store});
    auto complete = std::make_shared<std::promise<dcp::TaskOutcome>>();
    auto result = complete->get_future();
    const dcp::TaskStreamChildRequest childMetadata{
        {dcp::GenerateUuidV4(), 1, 1, 4096, std::chrono::steady_clock::now() + std::chrono::seconds(2)},
        {reader.Get<std::string>("plugin_id"), "double"},
        {root.at("task").get<std::string>(), root.at("plugin").get<std::string>(), workflowNodeId},
        {}
    };
    client.InvokeTaskAsync(
        childMetadata, dcp::payload::Payload(std::string("1")), *streams, {},
        [complete](dcp::TaskOutcome outcome) { complete->set_value(std::move(outcome)); }
    );
    const bool ready = result.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
    const bool closedRejected = ready && result.get().Code() == ExecutionCode::kInvalidArgument;
    client.Close();
    streams->Close();
    const bool drained = client.WaitDrained(std::chrono::seconds(2)) && streams->WaitDrained(std::chrono::seconds(2));
    streams.reset();
    store.reset();
    std::filesystem::remove_all(directory);
    Json report{
        {"forged_node_scope_rejected", nodeRejected},
        {"forged_plugin_scope_rejected", pluginRejected},
        {"closed_workflow_scope_rejected", closedRejected},
        {"outbound_drained", drained}
    };
    std::cout << report.dump() << '\n';
    return nodeRejected && pluginRejected && closedRejected && drained ? 0 : 1;
}
}  // namespace

int main(int argc, char* argv[])
{
    try {
        const dcp::YamlReader reader(dcp::ParseConfigPath(argc, argv, "conf/platform.yaml"));
        if (reader.GetOr<bool>("verify_rejection", false) || reader.GetOr<bool>("verify_duplicate", false)) {
            return VerifyRejection(reader);
        }
        throw std::invalid_argument("必须选择 M1 协议诊断模式");
    } catch (const std::exception& error) {
        std::cerr << "M1 测试插件失败：" << error.what() << '\n';
        return 1;
    }
}

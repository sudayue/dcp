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
#include "infra/config/YamlReader.h"
#include "infra/crypto/Sha256.h"
#include "infra/identity/Uuid.h"
#include "node_execution_v9.pb.h"
#include "plugin_runtime_v9.pb.h"
#include "plugins/framework/application/HostProcessExitGuard.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"

namespace {
using dcp::execution_contract::ExecutionSuccess;
using Json = nlohmann::json;
using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionOutcome;
using dcp::execution_contract::ExecutionPayload;
using dcp::execution_contract::PayloadEncoding;

std::string Digest()
{
    dcp::crypto::Sha256 hash;
    std::ifstream executable("/proc/self/exe", std::ios::binary);
    std::array<char, 65536> buffer{};
    while (executable) {
        executable.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        hash.Update(buffer.data(), static_cast<std::size_t>(executable.gcount()));
    }
    if (!executable.eof()) {
        throw std::runtime_error("测试插件摘要计算失败");
    }
    return hash.Finish();
}

Json TaskJson(
    const dcp::execution_contract::ExecutionRequest& request, const std::string& rootTaskId, const std::string& taskId
)
{
    if (taskId.empty()) {
        throw std::runtime_error("测试计算未收到任务身份");
    }
    return {{"root", rootTaskId}, {"task", taskId}, {"request_id", request.requestId}, {"pid", getpid()}};
}

class Double final : public dcp::plugin::PluginExecutor
{
public:
    Double(std::string marker, std::string release, bool cooperative)
        : m_marker(std::move(marker))
        , m_release(std::move(release))
        , m_cooperative(cooperative)
    {
    }
    dcp::plugin::ExecutorOutcome Execute(
        const dcp::plugin::ExecutionRequest& request, const dcp::plugin::PluginExecutionContext& context
    ) override
    {
        const auto inputDocument = Json::parse(request.input.Bytes());
        const auto input = inputDocument.is_object() ? inputDocument.at("value").get<int>() : inputDocument.get<int>();
        if (input < -1000000 || input > 1000000) {
            return dcp::plugin::ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "测试整数超出范围");
        }
        if (input == 900001 && !m_marker.empty()) {
            auto trace = TaskJson(request, context.rootTaskId, context.taskId);
            trace["input"] = input;
            const auto temporary = m_marker + ".tmp";
            {
                std::ofstream marker(temporary);
                marker << trace.dump();
                if (!marker) {
                    throw std::runtime_error("无法发布测试执行中的 taskId");
                }
            }
            std::filesystem::rename(temporary, m_marker);
            while (!std::filesystem::exists(m_release)) {
                if (m_cooperative && context.stopRequested && context.stopRequested()) {
                    return dcp::plugin::ExecutorOutcome::Failed(ExecutionCode::kUnavailable, "测试挂起计算已停止");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
        }
        Json result{{"value", input * 2}, {"trace", TaskJson(request, context.rootTaskId, context.taskId)}};
        if (inputDocument.is_object()) {
            result["padding"] = inputDocument.at("padding");
        }
        return dcp::plugin::ExecutorOutcome::Succeeded(result.dump());
    }

private:
    std::string m_marker;
    std::string m_release;
    bool m_cooperative;
};

class SplitSum final : public dcp::plugin::PluginWorkflowExecutor
{
public:
    SplitSum(dcp::PluginId target, dcp::PluginId workflowTarget)
        : m_target(std::move(target))
        , m_workflowTarget(std::move(workflowTarget))
    {
    }
    dcp::plugin::ExecutorOutcome ExecuteWorkflow(
        const dcp::execution_contract::ExecutionRequest& request, const dcp::plugin::WorkflowContext& context
    ) override
    {
        auto input = Json::parse(request.input.Bytes());
        std::string padding;
        if (request.operation == "data_roundtrip") {
            padding = input.at("padding").get<std::string>();
            input = input.at("numbers");
        }
        if (request.operation == "nested_sum") {
            const auto levels = input.at("levels").get<int>();
            if (levels < 1 || levels > 16) {
                return dcp::plugin::ExecutorOutcome::Failed(ExecutionCode::kInvalidArgument, "嵌套层数必须在1到16之间");
            }
            if (levels > 1) {
                input["levels"] = levels - 1;
                auto result = context.ForPlugin(m_workflowTarget).Call("nested_sum", input.dump(), 65536);
                if (!result.IsSucceeded()) {
                    return {
                        std::get<dcp::execution_contract::ExecutionFailure>(std::move(result.value)),
                        std::move(result.message)
                    };
                }
                auto summary = Json::parse(std::get<ExecutionSuccess>(result.value).result.Bytes());
                summary["ancestors"].push_back(summary["workflow"]);
                summary["workflow"] = TaskJson(request, context.RootTaskId(), context.TaskId());
                return dcp::plugin::ExecutorOutcome::Succeeded(summary.dump());
            }
            input = input.at("numbers");
        }
        const auto values = input.get<std::vector<int>>();
        std::vector<std::string> calls;
        for (const auto value : values) {
            Json childInput = value;
            if (!padding.empty()) {
                childInput = {{"value", value}, {"padding", padding}};
            }
            calls.push_back(childInput.dump());
        }
        context.ReportProgress({"Calling", 0, values.size()});
        const auto results = context.ForPlugin(m_target).Call(
            "double", std::move(calls), {4, dcp::plugin::CallFailurePolicy::kStopPending},
            padding.empty() ? 4096 : padding.size() + 4096
        );
        Json failures = Json::array();
        for (std::size_t index = 0; index < results.size(); ++index) {
            if (!results[index].IsSucceeded()) {
                failures.push_back(
                    {{"index", index},
                     {"code", static_cast<int>(results[index].Code())},
                     {"message", results[index].message}}
                );
            }
        }
        int sum = 0;
        Json children = Json::array();
        for (const auto& result : results) {
            if (!result.IsSucceeded()) {
                return dcp::plugin::ExecutorOutcome::Failed(result.Code(), "集合子调用失败：" + failures.dump());
            }
            auto child = Json::parse(std::get<ExecutionSuccess>(result.value).result.Bytes());
            sum += child.at("value").get<int>();
            const auto& actualReceipt = std::get<ExecutionSuccess>(result.value).receipt;
            const auto& receipt = actualReceipt;
            child["receipt"] = {
                {"plugin_id", receipt.target.pluginId},
                {"version", receipt.target.version},
                {"package_digest", receipt.target.packageDigest},
                {"operation", receipt.operation},
                {"plugin_instance_id", receipt.pluginInstanceId}
            };
            children.push_back(std::move(child));
        }
        Json result{
            {"sum", sum},
            {"children", std::move(children)},
            {"workflow", TaskJson(request, context.RootTaskId(), context.TaskId())},
            {"ancestors", Json::array()}
        };
        return dcp::plugin::ExecutorOutcome::Succeeded(result.dump());
    }

private:
    dcp::PluginId m_target;
    dcp::PluginId m_workflowTarget;
};

int VerifyRejection(const dcp::YamlReader& reader)
{
    const bool duplicate = reader.GetOr<bool>("verify_duplicate", false);
    const auto saved = Json::parse(reader.Get<std::string>("scope_json"));
    const std::string taskId = duplicate ? saved.at("task").get<std::string>() : dcp::GenerateUuidV4();
    const auto nodeEndpoint = reader.Get<std::string>("node_endpoint");
    const auto pluginEndpoint = reader.Get<std::string>("plugin_endpoint");
    const auto nodeIdentity = [](const std::string& endpoint) {
        brpc::Channel channel;
        if (channel.Init(endpoint.c_str(), nullptr) != 0) {
            throw std::runtime_error("节点探测通道失败");
        }
        dcp::node::v9::NodeExecutionService_Stub stub(&channel);
        dcp::node::v9::WorkerProbeRequest request;
        request.set_protocol_version(9);
        dcp::node::v9::WorkerProbeResponse response;
        brpc::Controller controller;
        stub.WorkerProbe(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            throw std::runtime_error("节点探测失败");
        }
        return response.instance_id();
    };
    const auto pluginIdentity = [](const std::string& endpoint) {
        brpc::Channel channel;
        if (channel.Init(endpoint.c_str(), nullptr) != 0) {
            throw std::runtime_error("插件探测通道失败");
        }
        dcp::plugin::v9::PluginRuntimeService_Stub stub(&channel);
        dcp::plugin::v9::ProbeRequest request;
        request.set_protocol_version(9);
        dcp::plugin::v9::ProbeResponse response;
        brpc::Controller controller;
        stub.Probe(&controller, &request, &response, nullptr);
        if (controller.Failed()) {
            throw std::runtime_error("插件探测失败");
        }
        return response.instance_id();
    };
    dcp::execution_contract::BoundExecution invocation;
    invocation.target = {reader.Get<std::string>("plugin_id"), "1.0.0", Digest()};
    invocation.request = {
        duplicate ? saved.at("request_id").get<std::string>() : dcp::GenerateUuidV4(),
        "double",
        {PayloadEncoding::kJson, duplicate ? saved.at("input").dump() : "1"}
    };
    invocation.binding.taskId = taskId;
    invocation.binding.rootTaskId = saved.at("root");
    invocation.binding.pluginInstanceId = pluginIdentity(pluginEndpoint);
    invocation.binding.nodeInstanceId = nodeIdentity(nodeEndpoint);
    invocation.binding.controlInstanceId = dcp::GenerateUuidV4();
    invocation.maxResultBytes = 4096;
    invocation.remainingTimeoutMs = 1000;
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.timeout_ms = 2000;
    options.max_retry = 0;
    const dcp::execution_contract::ExecutionAuthorization metadata{
        dcp::execution_contract::MakePluginSelection(invocation),
        invocation.binding,
        invocation.request.requestId,
        invocation.remainingTimeoutMs,
        invocation.maxResultBytes,
        invocation.request.input.ByteSize(),
        invocation.binding.controlInstanceId,
        invocation.request.input.Encoding()
    };
    brpc::Channel channel;
    if (channel.Init(nodeEndpoint.c_str(), &options) != 0) {
        throw std::runtime_error("拒绝测试无法连接正式节点");
    }
    dcp::task_stream::v9::TaskStreamOpenRequest publish;
    publish.set_protocol_version(9);
    dcp::protocol::v9::WriteStreamAuthorization(
        metadata, metadata.binding.nodeInstanceId, publish.mutable_invocation()
    );
    dcp::task_stream::v9::TaskStreamOpenResponse published;
    brpc::Controller publication;
    publication.set_max_retry(0);
    dcp::node::v9::NodeExecutionService_Stub node(&channel);
    node.PublishTask(&publication, &publish, &published, nullptr);
    const bool nodeRejected = !publication.Failed() && !published.accepted() && published.has_error();
    auto authorization = metadata;
    authorization.requesterInstanceId = authorization.binding.pluginInstanceId;
    dcp::task::v9::AuthorizeExecutionRequest request;
    dcp::protocol::v9::WriteAuthorization(authorization, authorization.binding.nodeInstanceId, &request);
    dcp::task::v9::AuthorizeExecutionResponse response;
    brpc::Controller execution;
    execution.set_max_retry(0);
    dcp::task::v9::TaskInvocationService_Stub subscriber(&channel);
    subscriber.AuthorizeExecution(&execution, &request, &response, nullptr);
    const bool pluginRejected = !execution.Failed() && !response.authorized() && response.has_error();
    if (duplicate) {
        std::cout
            << Json{{"duplicate_publish_rejected", nodeRejected}, {"duplicate_execution_authorization_rejected", pluginRejected}}
                   .dump()
            << '\n';
        return nodeRejected && pluginRejected ? 0 : 1;
    }
    const auto root = Json::parse(reader.Get<std::string>("workflow_scope_json"));
    dcp::execution_contract::ChildInvocation child;
    child.target = {reader.Get<std::string>("plugin_id"), "1.0.0", Digest()};
    child.request = {dcp::GenerateUuidV4(), "double", {PayloadEncoding::kJson, "1"}};
    child.callerTaskId = root.at("task").get<std::string>();
    const auto workflowNodeId = nodeIdentity(reader.Get<std::string>("workflow_node_endpoint"));
    dcp::TaskInvocationClient client(
        reader.Get<std::string>("workflow_node_endpoint"), dcp::plugin::BindPluginTaskRpc(), dcp::GenerateUuidV4()
    );
    const auto directory = std::filesystem::temp_directory_path() / ("dcp-m1-rejection-" + dcp::GenerateUuidV4());
    dcp::storage::FileStoreOptions files;
    files.directory = directory;
    files.minFreeBytes = 0;
    auto store = std::make_shared<dcp::storage::FileStore>(files);
    auto streams = std::make_unique<dcp::TaskStream>(dcp::TaskStreamOptions{store});
    auto complete = std::make_shared<std::promise<dcp::TaskOutcome>>();
    auto result = complete->get_future();
    const dcp::execution_contract::ChildCallMetadata childMetadata{
        {dcp::execution_contract::MakePluginSelection(child), child.request.requestId, child.request.input.ByteSize(),
         child.remainingTimeoutMs, child.maxResultBytes, child.request.input.Encoding()},
        child.callerTaskId,
        workflowNodeId,
        {},
        root.at("plugin").get<std::string>(),
        {}
    };
    client.InvokeTaskAsync(
        childMetadata, dcp::payload::Payload(std::move(child.request.input).TakeBytes()),
        std::chrono::steady_clock::now() + std::chrono::seconds(2), *streams, {},
        [complete](dcp::TaskOutcome outcome) { complete->set_value(std::move(outcome)); }, workflowNodeId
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
        const dcp::YamlReader reader(dcp::ParseConfigPath(argc, argv, "config/platform.yaml"));
        if (reader.GetOr<bool>("verify_rejection", false) || reader.GetOr<bool>("verify_duplicate", false)) {
            return VerifyRejection(reader);
        }
        auto options = dcp::plugin::ReadPluginProcessOptions(reader);
        const auto digest = Digest();
        dcp::PluginDefinition descriptor;
        descriptor.release.pluginId = reader.Get<std::string>("plugin_id");
        descriptor.displayName = "M1 独立进程验收插件";
        descriptor.release.version = "1.0.0";
        descriptor.release.packageDigest = digest;
        descriptor.limits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 32 * 1024 * 1024};
        descriptor.operations = {
            {"data_roundtrip", PayloadEncoding::kJson, PayloadEncoding::kJson, dcp::PluginOperationKind::kWorkflow,
             dcp::PluginOperationVisibility::kPublic},
            {"nested_sum", PayloadEncoding::kJson, PayloadEncoding::kJson, dcp::PluginOperationKind::kWorkflow,
             dcp::PluginOperationVisibility::kPublic},
            {"split_sum", PayloadEncoding::kJson, PayloadEncoding::kJson, dcp::PluginOperationKind::kWorkflow,
             dcp::PluginOperationVisibility::kPublic},
            {"double", PayloadEncoding::kJson, PayloadEncoding::kJson, dcp::PluginOperationKind::kCompute,
             dcp::PluginOperationVisibility::kInternal}
        };
        const auto computeId = reader.GetOr<std::string>("compute_plugin_id", descriptor.release.pluginId);
        const auto marker = reader.GetOr<std::string>("gate_marker", {});
        const auto release = reader.GetOr<std::string>("gate_release", {});
        const bool cooperative = !reader.GetOr<bool>("gate_noncooperative", false);
        dcp::plugin::PluginHostApp host(
            options,
            [descriptor, computeId, digest, marker, release, cooperative](std::string&) {
                return std::optional<dcp::plugin::LoadedPlugin>{
                    {descriptor, std::make_unique<Double>(marker, release, cooperative),
                     std::make_unique<SplitSum>(dcp::PluginId(computeId), dcp::PluginId(descriptor.release.pluginId))}
                };
            }
        );
        dcp::plugin::HostProcessExitGuard exitGuard(host.ShutdownSignal());
        std::string error;
        if (!host.Start(error)) {
            throw std::runtime_error(error);
        }
        std::signal(SIGTERM, [](int) { brpc::AskToQuit(); });
        const bool healthy = host.RunUntilAskedToQuit();
        const bool drained = host.Stop();
        if (!drained) {
            dcp::plugin::HostProcessExitGuard::Fail();
        }
        return healthy && drained ? 0 : 1;
    } catch (const std::exception& error) {
        std::cerr << "M1 测试插件失败：" << error.what() << '\n';
        return 1;
    }
}

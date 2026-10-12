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
#include <openssl/evp.h>
#include <unistd.h>

#include "contracts/PluginContract.h"
#include "infra/config/YamlReader.h"
#include "infra/identity/Uuid.h"
#include "node_execution_v8.pb.h"
#include "plugin_runtime_v8.pb.h"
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
    const std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> hash(EVP_MD_CTX_new(), &EVP_MD_CTX_free);
    if (!hash || EVP_DigestInit_ex(hash.get(), EVP_sha256(), nullptr) != 1) {
        throw std::runtime_error("无法初始化测试插件摘要");
    }
    std::ifstream executable("/proc/self/exe", std::ios::binary);
    std::array<char, 65536> buffer{};
    while (executable) {
        executable.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        if (EVP_DigestUpdate(hash.get(), buffer.data(), static_cast<std::size_t>(executable.gcount())) != 1) {
            throw std::runtime_error("无法读取测试插件摘要");
        }
    }
    std::array<unsigned char, EVP_MAX_MD_SIZE> bytes{};
    unsigned int size = 0;
    if (!executable.eof() || EVP_DigestFinal_ex(hash.get(), bytes.data(), &size) != 1 || size != 32) {
        throw std::runtime_error("测试插件摘要计算失败");
    }
    constexpr std::string_view kHex = "0123456789abcdef";
    std::string result;
    for (unsigned int index = 0; index < size; ++index) {
        result.push_back(kHex[bytes[index] >> 4]);
        result.push_back(kHex[bytes[index] & 15]);
    }
    return result;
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
        return dcp::plugin::ExecutorOutcome::Succeeded(
            ExecutionPayload{"dcp.test.double", 1, PayloadEncoding::kJson, result.dump()}
        );
    }

private:
    std::string m_marker;
    std::string m_release;
    bool m_cooperative;
};

class SplitSum final : public dcp::plugin::PluginWorkflowExecutor
{
public:
    SplitSum(dcp::PluginRelease target, dcp::PluginRelease workflowTarget)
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
                dcp::execution_contract::ExecutionCall child;
                child.target = m_workflowTarget;
                child.request.operation = "nested_sum";
                child.request.input = {"dcp.test.nested", 1, PayloadEncoding::kJson, input.dump()};
                child.maxResultBytes = 65536;
                auto result = context.Call(std::move(child));
                if (!result.IsSucceeded()) {
                    return {
                        std::get<dcp::execution_contract::ExecutionFailure>(std::move(result.value)),
                        std::move(result.message)
                    };
                }
                auto summary = Json::parse(std::get<ExecutionSuccess>(result.value).result.Bytes());
                summary["ancestors"].push_back(summary["workflow"]);
                summary["workflow"] = TaskJson(request, context.RootTaskId(), context.TaskId());
                return dcp::plugin::ExecutorOutcome::Succeeded(
                    ExecutionPayload{"dcp.test.sum", 1, PayloadEncoding::kJson, summary.dump()}
                );
            }
            input = input.at("numbers");
        }
        const auto values = input.get<std::vector<int>>();
        std::vector<dcp::execution_contract::ExecutionCall> calls;
        for (const auto value : values) {
            dcp::execution_contract::ExecutionCall child;
            child.target = m_target;
            child.request.operation = "double";
            Json childInput = value;
            if (!padding.empty()) {
                childInput = {{"value", value}, {"padding", padding}};
            }
            child.request.input = {"dcp.test.number", 1, PayloadEncoding::kJson, childInput.dump()};
            child.maxResultBytes = padding.empty() ? 4096 : padding.size() + 4096;
            calls.push_back(std::move(child));
        }
        context.ReportProgress({"Calling", 0, values.size()});
        const auto results = context.Call(std::move(calls), {4, dcp::plugin::CallFailurePolicy::kStopPending});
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
        return dcp::plugin::ExecutorOutcome::Succeeded(
            ExecutionPayload{"dcp.test.sum", 1, PayloadEncoding::kJson, result.dump()}
        );
    }

private:
    dcp::PluginRelease m_target;
    dcp::PluginRelease m_workflowTarget;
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
        dcp::node::v8::NodeExecutionService_Stub stub(&channel);
        dcp::node::v8::WorkerProbeRequest request;
        request.set_protocol_version(8);
        dcp::node::v8::WorkerProbeResponse response;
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
        dcp::plugin::v8::PluginRuntimeService_Stub stub(&channel);
        dcp::plugin::v8::ProbeRequest request;
        request.set_protocol_version(8);
        dcp::plugin::v8::ProbeResponse response;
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
        {"dcp.test.number", 1, PayloadEncoding::kJson, duplicate ? saved.at("input").dump() : "1"}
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
    dcp::execution::v8::ExecuteRequest encoded;
    dcp::protocol::v8::WriteInvocation(std::move(invocation), "", &encoded);
    const auto execute = [&](const std::string& endpoint, bool node) {
        brpc::Channel channel;
        if (channel.Init(endpoint.c_str(), &options) != 0) {
            throw std::runtime_error("拒绝测试无法连接真实进程");
        }
        auto request = encoded;
        request.set_expected_instance_id(
            node ? encoded.binding().node_instance_id() : encoded.binding().plugin_instance_id()
        );
        dcp::execution::v8::ExecuteResponse response;
        brpc::Controller controller;
        controller.set_max_retry(0);
        if (node) {
            dcp::node::v8::NodeExecutionService_Stub stub(&channel);
            stub.Execute(&controller, &request, &response, nullptr);
        } else {
            dcp::plugin::v8::PluginRuntimeService_Stub stub(&channel);
            stub.Execute(&controller, &request, &response, nullptr);
        }
        return !controller.Failed() && response.has_error() &&
               (response.error().code() == dcp::execution::v8::ExecutionError::INVALID_ARGUMENT ||
                response.error().code() == dcp::execution::v8::ExecutionError::INSTANCE_MISMATCH ||
                response.error().code() == dcp::execution::v8::ExecutionError::UNAVAILABLE);
    };
    const bool nodeRejected = execute(reader.Get<std::string>("node_endpoint"), true);
    const bool pluginRejected = execute(reader.Get<std::string>("plugin_endpoint"), false);
    if (duplicate) {
        std::cout
            << Json{{"duplicate_node_execute_rejected", nodeRejected}, {"duplicate_plugin_execute_rejected", pluginRejected}}
                   .dump()
            << '\n';
        return nodeRejected && pluginRejected ? 0 : 1;
    }
    const auto root = Json::parse(reader.Get<std::string>("workflow_scope_json"));
    dcp::execution_contract::ChildInvocation child;
    child.target = {reader.Get<std::string>("plugin_id"), "1.0.0", Digest()};
    child.request = {dcp::GenerateUuidV4(), "double", {"dcp.test.number", 1, PayloadEncoding::kJson, "1"}};
    child.callerTaskId = root.at("task").get<std::string>();
    const auto workflowNodeId = nodeIdentity(reader.Get<std::string>("workflow_node_endpoint"));
    dcp::TaskInvocationClient client(
        reader.Get<std::string>("workflow_node_endpoint"), dcp::plugin::BindPluginTaskRpc(), dcp::GenerateUuidV4()
    );
    auto complete = std::make_shared<std::promise<dcp::execution_contract::ExecutionOutcome>>();
    auto result = complete->get_future();
    client.InvokeAsync(
        std::move(child), std::chrono::steady_clock::now() + std::chrono::seconds(2),
        [complete](dcp::execution_contract::ExecutionOutcome outcome) { complete->set_value(std::move(outcome)); },
        workflowNodeId
    );
    const bool ready = result.wait_for(std::chrono::seconds(3)) == std::future_status::ready;
    const bool closedRejected = ready && result.get().Code() == ExecutionCode::kInvalidArgument;
    client.Close();
    const bool drained = client.WaitDrained(std::chrono::seconds(2));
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
            {"data_roundtrip",
             {"dcp.test.data.input", 1, PayloadEncoding::kJson},
             {"dcp.test.sum", 1, PayloadEncoding::kJson},
             dcp::PluginOperationKind::kWorkflow,
             dcp::PluginOperationVisibility::kPublic},
            {"nested_sum",
             {"dcp.test.nested", 1, PayloadEncoding::kJson},
             {"dcp.test.sum", 1, PayloadEncoding::kJson},
             dcp::PluginOperationKind::kWorkflow,
             dcp::PluginOperationVisibility::kPublic},
            {"split_sum",
             {"dcp.test.numbers", 1, PayloadEncoding::kJson},
             {"dcp.test.sum", 1, PayloadEncoding::kJson},
             dcp::PluginOperationKind::kWorkflow,
             dcp::PluginOperationVisibility::kPublic},
            {"double",
             {"dcp.test.number", 1, PayloadEncoding::kJson},
             {"dcp.test.double", 1, PayloadEncoding::kJson},
             dcp::PluginOperationKind::kCompute,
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
                     std::make_unique<SplitSum>(
                         dcp::PluginRelease{computeId, "1.0.0", digest},
                         dcp::PluginRelease{descriptor.release.pluginId, "1.0.0", digest}
                     )}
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

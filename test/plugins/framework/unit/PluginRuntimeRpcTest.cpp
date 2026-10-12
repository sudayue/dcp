/** @file PluginRuntimeRpcTest.cpp
 * @brief 真实 v3 RPC 对业务字节、实例隔离和期限的消费者验证。
 */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "contracts/PluginContract.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/execution/PluginRuntime.h"
#include "plugins/framework/execution/PluginRuntimeRpc.h"
#include "support/InvocationTestSupport.h"
#include "transport/ExecutionCodec.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;
using execution_contract::PayloadEncoding;

class RpcEchoExecutor final : public PluginExecutor
{
public:
    dcp::plugin::ExecutorOutcome Execute(const ExecutionRequest& request, const PluginExecutionContext&) override
    {
        ++calls;
        std::unique_lock<std::mutex> lock(m_mutex);
        m_condition.wait(lock, [this] { return !m_blocked; });
        if (wrongOutputSchema) {
            return dcp::plugin::ExecutorOutcome::Succeeded(test::ClonePayload(request.input));
        }
        return dcp::plugin::ExecutorOutcome::Succeeded(request.input.Bytes());
    }

    void Block()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked = true;
    }

    void Release()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_blocked = false;
        m_condition.notify_all();
    }

    std::atomic<int> calls{0};
    bool wrongOutputSchema = false;

private:
    std::mutex m_mutex;
    std::condition_variable m_condition;
    bool m_blocked = false;
};

class PluginRuntimeRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_descriptor.release.pluginId = "test.echo";
        m_descriptor.displayName = "字节回显测试插件";
        m_descriptor.release.version = "1.0";
        m_descriptor.release.packageDigest.assign(64, 'a');
        m_descriptor.operations = {
            {"echo.copy", {"test.input", 1, PayloadEncoding::kProtobuf}, {"test.output", 1, PayloadEncoding::kProtobuf}}
        };
        m_descriptor.limits.maxRunning = 1;
        m_descriptor.limits.maxQueued = 1;
        m_descriptor.limits.maxQueuedBytes = 2 * payload::kChunkBytes;
        m_descriptor.limits.maxInputBytes = 2 * payload::kChunkBytes;
        m_descriptor.limits.maxResultBytes = 2 * payload::kChunkBytes;
        ComputeRuntimeOptions options;
        options.instanceId = GenerateUuidV4();
        options.maxRunning = m_descriptor.limits.maxRunning;
        options.maxQueued = m_descriptor.limits.maxQueued;
        options.maxQueuedBytes = m_descriptor.limits.maxQueuedBytes;
        options.maxPayloadBytes = m_descriptor.limits.maxInputBytes;
        options.maxResultBytes = m_descriptor.limits.maxResultBytes;
        options.executionTimeout = std::chrono::milliseconds::zero();
        auto executor = std::make_unique<RpcEchoExecutor>();
        m_observer = executor.get();
        m_runtime = std::make_unique<PluginRuntime>(
            std::move(executor), options, m_descriptor, "echo-test-1",
            [this](execution_contract::ExecutionAuthorization& metadata) { return m_authorize(metadata); }
        );
        m_directory = std::filesystem::temp_directory_path() / ("dcp-plugin-stream-" + GenerateUuidV4());
        payload::FileStoreOptions storage;
        storage.directory = m_directory / "server";
        storage.minFreeBytes = 0;
        m_files = std::make_shared<payload::FileStore>(storage);
        TaskStreamOptions streams;
        streams.files = m_files;
        m_rpc = std::make_unique<PluginRuntimeRpc>(*m_runtime, streams);
        ASSERT_EQ(m_server.AddService(m_rpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        const auto endpoint = "127.0.0.1:" + std::to_string(m_server.listen_address().port);
        brpc::ChannelOptions channelOptions;
        channelOptions.protocol = "baidu_std";
        channelOptions.timeout_ms = 1000;
        channelOptions.max_retry = 0;
        ASSERT_EQ(m_channel.Init(endpoint.c_str(), &channelOptions), 0);
    }

    void TearDown() override
    {
        if (m_observer) {
            m_observer->Release();
        }
        if (m_runtime) {
            m_runtime->RequestStop();
        }
        m_rpc->CloseStreams();
        EXPECT_TRUE(m_rpc->WaitStreamsDrained(std::chrono::seconds(1)));
        m_server.Stop(0);
        m_server.Join();
        if (m_runtime) {
            EXPECT_TRUE(m_runtime->WaitStopped());
        }
        m_rpc.reset();
        m_files.reset();
        std::filesystem::remove_all(m_directory);
    }

    BoundExecution Invocation(std::string bytes) const
    {
        BoundExecution invocation;
        invocation.target = {
            m_descriptor.release.pluginId, m_descriptor.release.version, m_descriptor.release.packageDigest
        };
        invocation.request = {
            GenerateUuidV4(), "echo.copy", {"test.input", 1, PayloadEncoding::kProtobuf, std::move(bytes)}
        };
        const auto rootId = GenerateUuidV4();
        invocation.binding = {rootId, rootId, GenerateUuidV4(), GenerateUuidV4(), m_runtime->InstanceId()};
        invocation.remainingTimeoutMs = 1000;
        invocation.maxResultBytes = 1024;
        return invocation;
    }

    execution::v8::ExecuteRequest Request(const BoundExecution& invocation, const std::string& instanceId) const
    {
        execution::v8::ExecuteRequest request;
        protocol::v8::WriteInvocation(dcp::test::CloneInvocation(invocation), instanceId, &request);
        return request;
    }

    execution::v8::ExecuteResponse Call(const execution::v8::ExecuteRequest& request)
    {
        execution::v8::ExecuteResponse response;
        brpc::Controller controller;
        v8::PluginRuntimeService_Stub stub(&m_channel);
        stub.Execute(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return response;
    }

    ExecutionOutcome Decode(execution::v8::ExecuteResponse response, const BoundExecution& invocation) const
    {
        return protocol::v8::ReadOutcome(
            std::move(response), invocation.request.requestId, execution_contract::MakePluginSelection(invocation),
            m_descriptor.operations.front().output, invocation.maxResultBytes
        );
    }

    task_stream::v8::TaskStreamOpenRequest StreamRequest(const BoundExecution& invocation) const
    {
        execution_contract::ExecutionAuthorization metadata{
            execution_contract::MakePluginSelection(invocation),
            invocation.binding,
            invocation.request.requestId,
            invocation.remainingTimeoutMs,
            invocation.maxResultBytes,
            invocation.request.input.ByteSize(),
            invocation.binding.nodeInstanceId
        };
        task_stream::v8::TaskStreamOpenRequest request;
        request.set_protocol_version(8);
        protocol::v8::WriteStreamAuthorization(metadata, m_runtime->InstanceId(), request.mutable_invocation());
        return request;
    }
    TaskOutcome CallStream(BoundExecution invocation)
    {
        payload::FileStoreOptions storage;
        storage.directory = m_directory / "client";
        storage.minFreeBytes = 0;
        auto files = std::make_shared<payload::FileStore>(storage);
        TaskStreamOptions options;
        options.files = files;
        TaskStream streams(options);
        TaskStreamContext context;
        context.requestId = invocation.request.requestId;
        context.selection = execution_contract::MakePluginSelection(invocation);
        context.outputSchema = m_descriptor.operations.front().output;
        context.pluginInstanceId = m_runtime->InstanceId();
        context.inputBytes = invocation.request.input.ByteSize();
        context.maxInputBytes = m_descriptor.limits.maxInputBytes;
        context.maxResultBytes = invocation.maxResultBytes;
        context.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(invocation.remainingTimeoutMs);
        auto request = StreamRequest(invocation);
        auto schema = invocation.request.input.Schema();
        payload::Payload input(schema, std::move(invocation.request.input).TakeBytes());
        std::promise<TaskOutcome> completed;
        auto future = completed.get_future();
        brpc::Controller controller;
        auto session = streams.Create(controller, context, std::move(input), [&](TaskOutcome result) {
            completed.set_value(std::move(result));
        });
        task_stream::v8::TaskStreamOpenResponse response;
        v8::PluginRuntimeService_Stub stub(&m_channel);
        stub.ExecuteStream(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        EXPECT_TRUE(response.accepted());
        if (controller.Failed() || !response.accepted()) {
            session->FailHandshake("测试流握手失败");
        } else {
            session->StartInput();
        }
        auto result = future.get();
        streams.Close();
        EXPECT_TRUE(streams.WaitDrained(std::chrono::seconds(1)));
        return result;
    }
    std::filesystem::path m_directory;
    std::shared_ptr<payload::FileStore> m_files;
    TaskStreamContext StreamContext(const BoundExecution& invocation)
    {
        TaskStreamContext context;
        context.requestId = invocation.request.requestId;
        context.selection = execution_contract::MakePluginSelection(invocation);
        context.outputSchema = m_descriptor.operations.front().output;
        context.pluginInstanceId = m_runtime->InstanceId();
        context.inputBytes = invocation.request.input.ByteSize();
        context.maxInputBytes = m_descriptor.limits.maxInputBytes;
        context.maxResultBytes = invocation.maxResultBytes;
        context.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        return context;
    }
    std::shared_ptr<brpc::Channel> SourceChannel()
    {
        auto channel = std::make_shared<brpc::Channel>();
        brpc::ChannelOptions options;
        options.protocol = "baidu_std";
        options.max_retry = 0;
        EXPECT_EQ(channel->Init(("127.0.0.1:" + std::to_string(m_server.listen_address().port)).c_str(), &options), 0);
        return channel;
    }
    std::function<std::optional<ExecutionOutcome>(execution_contract::ExecutionAuthorization&)> m_authorize =
        [](auto&) { return std::optional<ExecutionOutcome>{}; };
    PluginDefinition m_descriptor;
    std::unique_ptr<PluginRuntime> m_runtime;
    std::unique_ptr<PluginRuntimeRpc> m_rpc;
    RpcEchoExecutor* m_observer = nullptr;
    brpc::Server m_server;
    brpc::Channel m_channel;
};

TEST_F(PluginRuntimeRpcTest, InvokePreservesRejectedHandshakeBeforeClosedCallback)
{
    TaskStream streams(TaskStreamOptions{m_files});
    auto invocation = Invocation("{}");
    auto context = StreamContext(invocation);
    auto request = StreamRequest(invocation);
    request.mutable_invocation()->set_requester_instance_id(GenerateUuidV4());
    std::promise<TaskOutcome> completed;
    auto result = completed.get_future();
    streams.Invoke(
        SourceChannel(), *v8::PluginRuntimeService::descriptor()->FindMethodByName("ExecuteStream"), std::move(request),
        context, payload::Payload(context.selection.input, "{}"),
        [&](TaskOutcome outcome) { completed.set_value(std::move(outcome)); }
    );
    ASSERT_EQ(result.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    const auto rejected = result.get();
    EXPECT_EQ(rejected.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(rejected.WasNotStarted());
    streams.Close();
    EXPECT_TRUE(streams.WaitDrained(std::chrono::seconds(1)));
    EXPECT_EQ(m_observer->calls.load(), 0);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
}

TEST_F(PluginRuntimeRpcTest, ClosingStreamCancelsHandshakeAndWaitsItsActualRpcTail)
{
    std::promise<void> entered;
    auto observing = entered.get_future();
    std::promise<void> release;
    auto released = release.get_future().share();
    m_authorize = [&entered, released](execution_contract::ExecutionAuthorization&) -> std::optional<ExecutionOutcome> {
        entered.set_value();
        released.wait();
        return std::nullopt;
    };
    TaskStream streams(TaskStreamOptions{m_files});
    auto invocation = Invocation("{}");
    auto context = StreamContext(invocation);
    auto request = StreamRequest(invocation);
    std::promise<TaskOutcome> completed;
    auto result = completed.get_future();
    std::atomic<int> notifications{0};
    streams.Invoke(
        SourceChannel(), *v8::PluginRuntimeService::descriptor()->FindMethodByName("ExecuteStream"), std::move(request),
        context, payload::Payload(context.selection.input, "{}"),
        [&](TaskOutcome outcome) {
            if (++notifications == 1) {
                completed.set_value(std::move(outcome));
            }
        }
    );
    EXPECT_EQ(observing.wait_for(std::chrono::seconds(1)), std::future_status::ready);
    EXPECT_GT(streams.Snapshot().callbackTails, 0U);
    streams.Close();
    const auto ready = result.wait_for(std::chrono::seconds(1));
    EXPECT_EQ(ready, std::future_status::ready);
    if (ready == std::future_status::ready) {
        EXPECT_FALSE(result.get().IsSucceeded());
    }
    EXPECT_TRUE(streams.WaitDrained(std::chrono::seconds(1)));
    release.set_value();
    EXPECT_EQ(notifications.load(), 1);
    EXPECT_EQ(m_observer->calls.load(), 0);
}

TEST_F(PluginRuntimeRpcTest, FormalStreamEntryDeliversLargeResultAsCallerOwnedFile)
{
    const std::string bytes(payload::kChunkBytes + 17, 'x');
    auto invocation = Invocation(bytes);
    invocation.maxResultBytes = m_descriptor.limits.maxResultBytes;
    auto result = CallStream(std::move(invocation));
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    auto& success = std::get<TaskSuccess>(result.value);
    EXPECT_FALSE(success.result.IsMemory());
    EXPECT_EQ(success.receipt.pluginInstanceId, m_runtime->InstanceId());
    m_runtime->RequestStop();
    m_rpc->CloseStreams();
    ASSERT_TRUE(m_rpc->WaitStreamsDrained(std::chrono::seconds(1)));
    ASSERT_TRUE(m_runtime->WaitStopped());
    auto body = std::move(success.result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(body));
    EXPECT_EQ(std::get<std::string>(body), bytes);
    EXPECT_EQ(m_observer->calls.load(), 1);
    EXPECT_EQ(m_files->Snapshot().usedBytes, 0U);
}

TEST_F(PluginRuntimeRpcTest, StreamHandshakeRejectsWrongSenderAndUnsupportedVersionBeforeBody)
{
    auto invocation = Invocation("{}");
    auto request = StreamRequest(invocation);
    request.mutable_invocation()->set_requester_instance_id(GenerateUuidV4());
    task_stream::v8::TaskStreamOpenResponse response;
    brpc::Controller controller;
    v8::PluginRuntimeService_Stub stub(&m_channel);
    stub.ExecuteStream(&controller, &request, &response, nullptr);
    ASSERT_FALSE(controller.Failed());
    EXPECT_FALSE(response.accepted());
    EXPECT_EQ(response.error().code(), execution::v8::ExecutionError::INSTANCE_MISMATCH);
    request = StreamRequest(invocation);
    request.set_protocol_version(7);
    brpc::Controller oldController;
    stub.ExecuteStream(&oldController, &request, &response, nullptr);
    ASSERT_FALSE(oldController.Failed());
    EXPECT_FALSE(response.accepted());
    EXPECT_EQ(response.error().code(), execution::v8::ExecutionError::INVALID_ARGUMENT);
    EXPECT_EQ(m_observer->calls.load(), 0);
    EXPECT_EQ(m_runtime->Snapshot().admission.sessions, 0U);
}

TEST_F(PluginRuntimeRpcTest, ProbeReportsExactDescriptorProcessInstanceAndProtocol)
{
    v8::ProbeRequest request;
    request.set_protocol_version(8);
    v8::ProbeResponse response;
    brpc::Controller controller;
    v8::PluginRuntimeService_Stub stub(&m_channel);
    stub.Probe(&controller, &request, &response, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_EQ(response.protocol_version(), 8);
    EXPECT_EQ(response.instance_id(), m_runtime->InstanceId());
    EXPECT_EQ(response.instance_name(), "echo-test-1");
    std::string error;
    const auto descriptor = protocol::v8::ReadPublication(response.plugin().definition(), error);
    ASSERT_TRUE(descriptor) << error;
    if (!descriptor) {
        return;
    }
    EXPECT_EQ(descriptor->release, m_descriptor.release);
    EXPECT_EQ(descriptor->operations, m_descriptor.operations);
    EXPECT_FALSE(response.stopping());
    EXPECT_EQ(response.activity(), 0U);
    EXPECT_EQ(response.live_sessions(), 0U);
}

TEST_F(PluginRuntimeRpcTest, StoppingProbeRemainsReadableWithoutReopeningExecutionAdmission)
{
    m_runtime->RequestStop();
    v8::ProbeRequest request;
    request.set_protocol_version(8);
    v8::ProbeResponse response;
    brpc::Controller controller;
    v8::PluginRuntimeService_Stub stub(&m_channel);
    stub.Probe(&controller, &request, &response, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    EXPECT_TRUE(response.stopping());
    EXPECT_EQ(response.instance_id(), m_runtime->InstanceId());
}

TEST_F(PluginRuntimeRpcTest, OpaqueBinaryRoundTripReturnsActualImplementationReceipt)
{
    const auto invocation = Invocation(std::string("A\0\xffZ", 4));
    const auto result = Decode(Call(Request(invocation, m_runtime->InstanceId())), invocation);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.Bytes(), invocation.request.input.Bytes());
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.Schema().id, "test.output");
    const auto& receipt = std::get<ExecutionSuccess>(result.value).receipt;
    ASSERT_FALSE(receipt.pluginInstanceId.empty());
    if (receipt.pluginInstanceId.empty()) {
        return;
    }
    EXPECT_EQ(receipt.target.pluginId, m_descriptor.release.pluginId);
    EXPECT_EQ(receipt.target.packageDigest, m_descriptor.release.packageDigest);
    EXPECT_EQ(receipt.pluginInstanceId, m_runtime->InstanceId());
    EXPECT_EQ(m_observer->calls.load(), 1);
}

TEST_F(PluginRuntimeRpcTest, RejectsStaleInstanceAndDifferentReleaseBeforeExecuting)
{
    auto invocation = Invocation("opaque");
    const auto stale = Decode(Call(Request(invocation, GenerateUuidV4())), invocation);
    EXPECT_EQ(stale.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_FALSE(stale.ExecutionMayContinue());
    invocation.target.packageDigest.assign(64, 'b');
    EXPECT_EQ(Decode(Call(Request(invocation, m_runtime->InstanceId())), invocation).Code(), ExecutionCode::kNotFound);
    EXPECT_EQ(m_observer->calls.load(), 0);
}

TEST_F(PluginRuntimeRpcTest, RejectsUnsupportedOperationSchemaAndProtocol)
{
    auto invocation = Invocation("opaque");
    invocation.request.operation = "echo.unknown";
    EXPECT_EQ(
        Decode(Call(Request(invocation, m_runtime->InstanceId())), invocation).Code(), ExecutionCode::kInvalidArgument
    );
    invocation = Invocation("opaque");
    invocation.request.input.SetSchema(
        {invocation.request.input.Schema().id, 2, invocation.request.input.Schema().encoding}
    );
    EXPECT_EQ(
        Decode(Call(Request(invocation, m_runtime->InstanceId())), invocation).Code(), ExecutionCode::kInvalidArgument
    );
    auto request = Request(invocation, m_runtime->InstanceId());
    request.set_protocol_version(2);
    EXPECT_EQ(Decode(Call(request), invocation).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_EQ(m_observer->calls.load(), 0);
}

TEST_F(PluginRuntimeRpcTest, EnforcesRequestedResultBudgetAndDeclaredOutputSchema)
{
    auto invocation = Invocation("123456");
    invocation.maxResultBytes = 5;
    const auto oversized = Decode(Call(Request(invocation, m_runtime->InstanceId())), invocation);
    EXPECT_EQ(oversized.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_FALSE(oversized.IsSucceeded());
    invocation = Invocation("123456");
    m_observer->wrongOutputSchema = true;
    const auto wrong = Decode(Call(Request(invocation, m_runtime->InstanceId())), invocation);
    EXPECT_EQ(wrong.Code(), ExecutionCode::kInternal);
    EXPECT_FALSE(wrong.IsSucceeded());
}

TEST_F(PluginRuntimeRpcTest, CallerDeadlineReportsUncertaintyAndKeepsActualExecutionAlive)
{
    m_observer->Block();
    auto invocation = Invocation("opaque");
    invocation.remainingTimeoutMs = 100;
    const auto result = Decode(Call(Request(invocation, m_runtime->InstanceId())), invocation);
    EXPECT_EQ(result.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(result.ExecutionMayContinue());
    EXPECT_EQ(m_runtime->Snapshot().compute.running, 1);
    v8::ProbeRequest probeRequest;
    probeRequest.set_protocol_version(8);
    v8::ProbeResponse probeResponse;
    brpc::Controller probeController;
    v8::PluginRuntimeService_Stub probeStub(&m_channel);
    probeStub.Probe(&probeController, &probeRequest, &probeResponse, nullptr);
    ASSERT_FALSE(probeController.Failed());
    EXPECT_EQ(probeResponse.running(), 1U);
    EXPECT_EQ(probeResponse.timed_out_running(), 1U);
    EXPECT_EQ(m_runtime->Snapshot().compute.state, ComputeRuntimeState::kRunning);
    EXPECT_EQ(m_observer->calls.load(), 1);
    m_observer->Release();
}

}  // namespace
}  // namespace dcp::plugin

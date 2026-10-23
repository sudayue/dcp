#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <brpc/stream.h>
#include <butil/iobuf.h>
#include <gtest/gtest.h>

#include "dcp/ProtocolNamespaces.h"
#include "infra/identity/Uuid.h"
#include "support/ScopeExit.h"
#include "task_execution.pb.h"
#include "task_stream_test.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;

TaskStreamContract DeliveryContract(const std::string& id, const std::string& instance, std::size_t bytes)
{
    TaskStreamContract context;
    context.request.requestId = id;
    context.selection = {{"test.delivery", "1.0.0"}, "compute"};

    context.inputEncoding = PayloadEncoding::kJson;
    context.outputEncoding = PayloadEncoding::kJson;
    context.pluginInstanceId = instance;
    context.request.inputSize = bytes;
    context.request.maxInputSize = 4 * payload::kChunkBytes;
    context.request.maxResultSize = 4 * payload::kChunkBytes;
    context.request.deadline = Clock::now() + 3s;
    return context;
}

class TestListener final
{
public:
    explicit TestListener(google::protobuf::Service& service)
    {
        if (m_server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            m_server.Start("127.0.0.1:0", nullptr) != 0) {
            throw std::runtime_error("直接交付流测试监听失败");
        }
    }
    ~TestListener()
    {
        m_server.Stop(0);
        m_server.Join();
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }

private:
    brpc::Server m_server;
};

void Connect(brpc::Channel& channel, const std::string& endpoint)
{
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.max_retry = 0;
    options.backup_request_ms = -1;
    options.timeout_ms = 3000;
    if (channel.Init(endpoint.c_str(), &options) != 0) {
        throw std::runtime_error("直接交付流测试通道失败");
    }
}

struct Completion
{
    std::shared_ptr<std::promise<TaskOutcome>> outcome = std::make_shared<std::promise<TaskOutcome>>();
    std::shared_ptr<std::atomic<int>> notifications = std::make_shared<std::atomic<int>>(0);
    TaskDone Done()
    {
        return [outcome = outcome, notifications = notifications](TaskOutcome result) {
            if (++*notifications == 1) {
                outcome->set_value(std::move(result));
            }
        };
    }
    TaskStreamSourceCallbacks Callbacks()
    {
        TaskStreamSourceCallbacks callbacks;
        callbacks.complete = Done();
        return callbacks;
    }
};

struct ReleaseOnExit
{
    std::promise<void>& promise;
    bool released = false;
    void Complete()
    {
        if (!released) {
            promise.set_value();
            released = true;
        }
    }
    ~ReleaseOnExit() { Complete(); }
};

class ExecutorService final : public test_stream::StreamTestService
{
public:
    ExecutorService(TaskStream& streams, TaskStreamContract contract, TaskStreamExecutorCallbacks callbacks)
        : m_streams(streams)
        , m_contract(std::move(contract))
        , m_callbacks(std::move(callbacks))
    {
    }
    void Open(
        google::protobuf::RpcController* raw, const test_stream::OpenRequest*, test_stream::OpenResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        std::string error;
        const auto size =
            TaskStream::ReadInputSize(*static_cast<brpc::Controller*>(raw), m_contract.request.maxInputSize, error);
        if (!size) {
            raw->SetFailed(error);
            return;
        }
        m_contract.request.inputSize = *size;
        retainedSession = m_streams.Accept(*static_cast<brpc::Controller*>(raw), m_contract, std::move(m_callbacks));
        response->set_accepted(retainedSession != nullptr);
    }
    std::shared_ptr<TaskStream::Session> retainedSession;

private:
    TaskStream& m_streams;
    TaskStreamContract m_contract;
    TaskStreamExecutorCallbacks m_callbacks;
};

class OwnedHandshakeService final : public rpc::task::PluginExecutionService
{
public:
    OwnedHandshakeService(TaskStream& streams, TaskStreamContract contract)
        : m_streams(streams)
        , m_contract(std::move(contract))
    {
    }
    ~OwnedHandshakeService() override
    {
        if (retainedSession) {
            retainedSession->Cancel();
        }
        test::RequireTestDrain(m_streams.WaitDrained(2s), "拥有型握手测试流");
    }
    void ExecuteTask(
        google::protobuf::RpcController* raw, const rpc::task::TaskAssignment* request,
        rpc::task::BoundTaskResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        TaskStreamExecutorCallbacks callbacks;
        callbacks.execute = [this](TaskRequest, TaskDone) { acceptedInput.set_value(); };
        retainedSession = m_streams.Accept(*static_cast<brpc::Controller*>(raw), m_contract, std::move(callbacks));
        opened.set_value();
        if (releaseHandshake.valid()) {
            releaseHandshake.wait();
        }
        if (delay > 0ms) {
            std::promise<void> delayElapsed;
            delayElapsed.get_future().wait_for(delay);
        }
        if (failRpc) {
            raw->SetFailed("模拟握手连接失败");
            return;
        }
        response->set_remaining_timeout(remaining.value_or(request->remaining_timeout()));
    }
    std::optional<std::uint64_t> remaining;
    std::chrono::milliseconds delay{0};
    bool failRpc = false;
    std::shared_future<void> releaseHandshake;
    std::promise<void> opened;
    std::promise<void> acceptedInput;
    std::shared_ptr<TaskStream::Session> retainedSession;

private:
    TaskStream& m_streams;
    TaskStreamContract m_contract;
};

class RejectedService final : public test_stream::StreamTestService
{
public:
    void Open(
        google::protobuf::RpcController*, const test_stream::OpenRequest*, test_stream::OpenResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        response->set_accepted(false);
    }
};

/** @brief 正式拥有型来源的拒绝对端，可分别门控领取完成权前和写回复前的真实尾部。 */
class HandshakeRejectingRelay final : public rpc::task::PluginExecutionService
{
public:
    explicit HandshakeRejectingRelay(TaskStreamContract contract)
        : contract(std::move(contract))
    {
    }
    ~HandshakeRejectingRelay() override
    {
        relay.Close();
        test::RequireTestDrain(relay.WaitDrained(2s), "握手拒绝中转");
    }
    void ExecuteTask(
        google::protobuf::RpcController* raw, const rpc::task::TaskAssignment*, rpc::task::BoundTaskResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        session = relay.Accept(*static_cast<brpc::Controller*>(raw), contract, callbacks);
        if (!session) {
            raw->SetFailed("握手拒绝中转无法接纳来源");
            return;
        }
        opened.set_value();
        if (beforeRejection.valid()) {
            beforeRejection.wait();
        }
        TaskReport original{
            execution_contract::ExecutionFailure{
                ExecutionCode::kTransportFailure, {}, std::nullopt, execution_contract::ExecutionFact::kNotStarted
            },
            "握手原失败"
        };
        auto normalized = session->RejectHandshake(original);
        EXPECT_FALSE(session->RejectHandshake(original).has_value());
        const auto& reply = normalized ? *normalized : original;
        protocol::WriteExecutionError(
            std::get<execution_contract::ExecutionFailure>(reply.value), reply.message, response->mutable_error()
        );
        encodedResponse = *response;
        rejected.set_value(std::move(normalized));
        if (beforeResponse.valid()) {
            beforeResponse.wait();
        }
    }
    TaskStreamContract contract;
    TaskRelayCallbacks callbacks;
    TaskRelay relay;
    std::shared_ptr<TaskRelay::Session> session;
    std::promise<void> opened;
    std::promise<std::optional<TaskReport>> rejected;
    rpc::task::BoundTaskResponse encodedResponse;
    std::shared_future<void> beforeRejection;
    std::shared_future<void> beforeResponse;
};

class DirectDeliveryStreamTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-delivery-" + GenerateUuidV4());
        auto files = [&](const char* name) {
            storage::FileStoreOptions options;
            options.directory = m_directory / name;
            options.minFreeSize = 0;
            options.maxTotalSize = 16 * payload::kChunkBytes;
            options.maxFileSize = 4 * payload::kChunkBytes;
            return std::make_shared<storage::FileStore>(options);
        };
        m_sourceFiles = files("source");
        m_consumerFiles = files("consumer");
        // 每端普通正文额度为 1 MiB；关键传输保底覆盖文件发送缓冲，较大正文完整落盘。
        m_sourceBudget = std::make_shared<memory::MemoryBudget>(4 * payload::kChunkBytes, 3 * payload::kChunkBytes);
        m_consumerBudget = std::make_shared<memory::MemoryBudget>(4 * payload::kChunkBytes, 3 * payload::kChunkBytes);
        TaskStreamOptions sourceOptions{m_sourceFiles};
        sourceOptions.memoryBudget = m_sourceBudget;
        TaskStreamOptions consumerOptions{m_consumerFiles};
        consumerOptions.memoryBudget = m_consumerBudget;
        m_source = std::make_unique<TaskStream>(std::move(sourceOptions));
        m_consumer = std::make_unique<TaskStream>(std::move(consumerOptions));
        m_instance = GenerateUuidV4();
    }
    void TearDown() override
    {
        if (m_source) {
            m_source->Close();
        }
        if (m_consumer) {
            m_consumer->Close();
        }
        if (m_source) {
            test::RequireTestDrain(m_source->WaitDrained(2s), "直接交付来源流");
        }
        if (m_consumer) {
            test::RequireTestDrain(m_consumer->WaitDrained(2s), "直接交付接收流");
        }
        m_source.reset();
        m_consumer.reset();
        m_sourceFiles.reset();
        m_consumerFiles.reset();
        if (!m_directory.empty()) {
            std::error_code error;
            std::filesystem::remove_all(m_directory, error);
            EXPECT_FALSE(error) << error.message();
        }
    }
    std::shared_ptr<TaskStream::Session> Send(
        const std::string& endpoint, TaskStreamContract contract, std::string bytes, TaskStreamSourceCallbacks callbacks
    )
    {
        brpc::Channel channel;
        Connect(channel, endpoint);
        brpc::Controller controller;
        auto session =
            m_source->Create(controller, std::move(contract), payload::Payload(std::move(bytes)), std::move(callbacks));
        if (!session) {
            return {};
        }
        test_stream::OpenRequest request;
        test_stream::OpenResponse response;
        test_stream::StreamTestService_Stub stub(&channel);
        stub.Open(&controller, &request, &response, nullptr);
        if (controller.Failed() || !response.accepted()) {
            session->FailHandshake("测试直接交付握手拒绝");
        } else {
            session->StartInput();
            session->StartInput();
        }
        return session;
    }
    std::shared_ptr<TaskStream::Session> InvokeOwned(
        const std::string& endpoint, const TaskStreamContract& contract, TaskStreamSourceCallbacks callbacks
    )
    {
        auto channel = std::make_shared<brpc::Channel>();
        Connect(*channel, endpoint);
        BoundExecution execution;
        execution.assignment = {
            contract.selection,
            {GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), GenerateUuidV4(), contract.pluginInstanceId},
            contract.request.requestId
        };
        execution.input = payload::Payload("{}");
        execution.deadline = contract.request.deadline;
        const auto* method = rpc::task::PluginExecutionService::descriptor()->FindMethodByName("ExecuteTask");
        return m_source->Invoke(std::move(channel), *method, std::move(execution), contract, std::move(callbacks));
    }
    TaskStreamExecutorCallbacks Echo(
        TaskStreamContract context, std::shared_ptr<std::atomic<int>> calls, bool wrongInstance = false
    )
    {
        TaskStreamExecutorCallbacks callbacks;
        callbacks.execute = [context = std::move(context), calls = std::move(calls),
                             wrongInstance](TaskRequest request, TaskDone done) {
            ++*calls;
            auto receipt = execution_contract::ExecutionReceipt{
                context.selection.release, context.selection.operation, context.pluginInstanceId
            };
            if (wrongInstance) {
                receipt.pluginInstanceId = GenerateUuidV4();
            }
            done(TaskOutcome::Succeeded(context.outputEncoding, std::move(request.input), "完成", receipt));
        };
        return callbacks;
    }
    std::filesystem::path m_directory;
    std::shared_ptr<storage::FileStore> m_sourceFiles;
    std::shared_ptr<storage::FileStore> m_consumerFiles;
    std::shared_ptr<memory::MemoryBudget> m_sourceBudget;
    std::shared_ptr<memory::MemoryBudget> m_consumerBudget;
    std::unique_ptr<TaskStream> m_source;
    std::unique_ptr<TaskStream> m_consumer;
    std::string m_instance;
};

TEST_F(DirectDeliveryStreamTest, OwnedBoundHandshakeTightensDeadlineFromItsStartWithoutDoubleChargingDelay)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    OwnedHandshakeService service(*m_consumer, context);
    service.remaining = 300;
    service.delay = 120ms;
    auto inputAccepted = service.acceptedInput.get_future();
    TestListener listener(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    const auto begin = Clock::now();
    auto session = InvokeOwned(listener.Endpoint(), context, completion.Callbacks());
    ASSERT_TRUE(session);
    ASSERT_EQ(inputAccepted.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(result.wait_until(begin + 240ms), std::future_status::timeout);
    ASSERT_EQ(result.wait_until(begin + 700ms), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(m_source->WaitDrained(1s));
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, OwnedHandshakeRejectsZeroOrExtendedRemoteWindowBeforeInput)
{
    for (const auto remaining : {std::uint64_t{0}, std::uint64_t{4000}, std::numeric_limits<std::uint64_t>::max()}) {
        const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
        OwnedHandshakeService service(*m_consumer, context);
        service.remaining = remaining;
        auto inputAccepted = service.acceptedInput.get_future();
        TestListener listener(service);
        Completion completion;
        auto result = completion.outcome->get_future();
        auto session = InvokeOwned(listener.Endpoint(), context, completion.Callbacks());
        ASSERT_TRUE(session);
        ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
        EXPECT_EQ(result.get().Code(), ExecutionCode::kTransportFailure);
        EXPECT_TRUE(m_source->WaitDrained(1s));
        EXPECT_TRUE(m_consumer->WaitDrained(1s));
        EXPECT_EQ(inputAccepted.wait_for(0ms), std::future_status::timeout);
        EXPECT_EQ(completion.notifications->load(), 1);
    }
}

TEST_F(DirectDeliveryStreamTest, CancelledOwnedHandshakeDoesNotRunLateRpcFailurePolicy)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    OwnedHandshakeService service(*m_consumer, context);
    std::promise<void> release;
    service.releaseHandshake = release.get_future().share();
    service.failRpc = true;
    auto opened = service.opened.get_future();
    TestListener listener(service);
    ReleaseOnExit releaseOnExit{release};
    Completion completion;
    auto result = completion.outcome->get_future();
    auto policies = std::make_shared<std::atomic<int>>(0);
    auto callbacks = completion.Callbacks();
    callbacks.handshakeFailure = [policies](int, std::string message) {
        ++*policies;
        return TaskOutcome::Failed(ExecutionCode::kInstanceMismatch, std::move(message));
    };
    auto session = InvokeOwned(listener.Endpoint(), context, std::move(callbacks));
    ASSERT_TRUE(session);
    ASSERT_EQ(opened.wait_for(1s), std::future_status::ready);
    session->Cancel();
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kCancelled);
    releaseOnExit.Complete();
    EXPECT_TRUE(m_source->WaitDrained(1s));
    EXPECT_TRUE(m_consumer->WaitDrained(1s));
    EXPECT_EQ(policies->load(), 0);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, RelayHandshakeRejectionNormalizesOnceAndPreservesItsRpcReplyTail)
{
    enum class PolicyMode
    {
        kAbsent,
        kRewrite,
        kThrow,
        kSuccess
    };
    for (const auto mode : {PolicyMode::kAbsent, PolicyMode::kRewrite, PolicyMode::kThrow, PolicyMode::kSuccess}) {
        SCOPED_TRACE(static_cast<int>(mode));
        const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
        HandshakeRejectingRelay service(context);
        auto policies = std::make_shared<std::atomic<int>>(0);
        if (mode != PolicyMode::kAbsent) {
            service.callbacks.classifyFailure = [policies, mode, context](TaskReport report) {
                ++*policies;
                if (mode == PolicyMode::kThrow) {
                    throw std::runtime_error("模拟握手失败政策异常");
                }
                if (mode == PolicyMode::kSuccess) {
                    return TaskReport{
                        TaskDelivered{
                            context.outputEncoding,
                            0,
                            {context.selection.release, context.selection.operation, context.pluginInstanceId}
                        },
                        "失败政策不能制造成功"
                    };
                }
                std::get<execution_contract::ExecutionFailure>(report.value).code = ExecutionCode::kUnavailable;
                return report;
            };
        }
        auto complete = std::make_shared<std::promise<TaskReport>>();
        auto completed = complete->get_future();
        auto notifications = std::make_shared<std::atomic<int>>(0);
        service.callbacks.complete = [complete, notifications](TaskReport report) {
            if (++*notifications == 1) {
                complete->set_value(std::move(report));
            }
            throw std::runtime_error("模拟拒绝观察者异常");
        };
        std::promise<void> release;
        service.beforeResponse = release.get_future().share();
        auto rejected = service.rejected.get_future();
        TestListener listener(service);
        ReleaseOnExit releaseOnExit{release};
        Completion completion;
        auto result = completion.outcome->get_future();
        auto source = InvokeOwned(listener.Endpoint(), context, completion.Callbacks());
        ASSERT_TRUE(source);
        ASSERT_EQ(rejected.wait_for(1s), std::future_status::ready);
        const auto canonical = rejected.get();
        if (!canonical.has_value()) {
            FAIL() << "首次握手拒绝应交付规范化报告";
        }
        ASSERT_EQ(completed.wait_for(1s), std::future_status::ready);
        EXPECT_EQ(completed.get(), *canonical);
        const auto expected =
            mode == PolicyMode::kRewrite ? ExecutionCode::kUnavailable : ExecutionCode::kTransportFailure;
        EXPECT_EQ(canonical->Code(), expected);
        EXPECT_TRUE(canonical->WasNotStarted());
        EXPECT_FALSE(service.relay.WaitDrained(20ms));
        EXPECT_EQ(result.wait_for(0ms), std::future_status::timeout);
        releaseOnExit.Complete();
        ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
        const auto outcome = result.get();
        EXPECT_EQ(outcome.Code(), expected);
        EXPECT_EQ(outcome.message, canonical->message);
        EXPECT_TRUE(outcome.WasNotStarted());
        EXPECT_TRUE(service.relay.WaitDrained(2s));
        EXPECT_TRUE(m_source->WaitDrained(2s));
        EXPECT_EQ(policies->load(), mode == PolicyMode::kAbsent ? 0 : 1);
        EXPECT_EQ(notifications->load(), 1);
        EXPECT_EQ(completion.notifications->load(), 1);
        EXPECT_EQ(service.relay.Snapshot().outgoingSize, 0U);
    }
}

TEST_F(DirectDeliveryStreamTest, CancelledRelayHandshakeEncodesLateFailureWithoutReclassifying)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    HandshakeRejectingRelay service(context);
    auto policies = std::make_shared<std::atomic<int>>(0);
    auto transportPolicies = std::make_shared<std::atomic<int>>(0);
    service.callbacks.classifyFailure = [policies, transportPolicies](TaskReport report) {
        ++*policies;
        if (report.Code() == ExecutionCode::kTransportFailure) {
            ++*transportPolicies;
        }
        return report;
    };
    auto complete = std::make_shared<std::promise<TaskReport>>();
    auto completed = complete->get_future();
    auto notifications = std::make_shared<std::atomic<int>>(0);
    service.callbacks.complete = [complete, notifications](TaskReport report) {
        if (++*notifications == 1) {
            complete->set_value(std::move(report));
        }
    };
    std::promise<void> release;
    service.beforeRejection = release.get_future().share();
    auto opened = service.opened.get_future();
    auto rejected = service.rejected.get_future();
    TestListener listener(service);
    ReleaseOnExit releaseOnExit{release};
    Completion completion;
    auto result = completion.outcome->get_future();
    auto source = InvokeOwned(listener.Endpoint(), context, completion.Callbacks());
    ASSERT_TRUE(source);
    ASSERT_EQ(opened.wait_for(1s), std::future_status::ready);
    service.session->Cancel();
    ASSERT_EQ(completed.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(completed.get().Code(), ExecutionCode::kCancelled);
    // 未握手的主动取消直接关闭两端，不为尚未返回的 RPC 延长流寿命。
    EXPECT_TRUE(service.relay.WaitDrained(500ms));
    EXPECT_FALSE(m_source->WaitDrained(20ms));
    releaseOnExit.Complete();
    ASSERT_EQ(rejected.wait_for(1s), std::future_status::ready);
    EXPECT_FALSE(rejected.get().has_value());
    ASSERT_TRUE(service.encodedResponse.has_error());
    execution_contract::ExecutionFailure encodedFailure;
    std::string encodedMessage;
    ASSERT_TRUE(protocol::ReadExecutionError(service.encodedResponse.error(), encodedFailure, encodedMessage));
    EXPECT_EQ(encodedFailure.code, ExecutionCode::kTransportFailure);
    EXPECT_EQ(encodedFailure.fact, execution_contract::ExecutionFact::kNotStarted);
    EXPECT_EQ(encodedMessage, "握手原失败");
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kTransportFailure);
    // brpc 已关闭绑定流，不能再发送这份业务拒绝；来源不得把未收到的证明当作已知事实。
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_FALSE(outcome.WasNotStarted());
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_EQ(policies->load(), 1);
    EXPECT_EQ(transportPolicies->load(), 0);
    EXPECT_EQ(notifications->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_EQ(m_sourceFiles->UsedSize(), 0U);
    EXPECT_EQ(m_source->Snapshot().sessions, 0U);
}

TEST_F(DirectDeliveryStreamTest, ClaimedRelayHandshakeKeepsItsPolicyDuringCancellation)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    HandshakeRejectingRelay service(context);
    auto policies = std::make_shared<std::atomic<int>>(0);
    auto entered = std::make_shared<std::promise<void>>();
    auto policyEntered = entered->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    service.callbacks.classifyFailure = [policies, entered, allowed](TaskReport report) {
        if (++*policies == 1) {
            entered->set_value();
            allowed.wait();
        }
        std::get<execution_contract::ExecutionFailure>(report.value).code = ExecutionCode::kUnavailable;
        return report;
    };
    auto complete = std::make_shared<std::promise<TaskReport>>();
    auto completed = complete->get_future();
    auto notifications = std::make_shared<std::atomic<int>>(0);
    service.callbacks.complete = [complete, notifications](TaskReport report) {
        if (++*notifications == 1) {
            complete->set_value(std::move(report));
        }
    };
    auto rejected = service.rejected.get_future();
    TestListener listener(service);
    ReleaseOnExit releaseOnExit{release};
    Completion completion;
    auto result = completion.outcome->get_future();
    auto source = InvokeOwned(listener.Endpoint(), context, completion.Callbacks());
    ASSERT_TRUE(source);
    ASSERT_EQ(policyEntered.wait_for(1s), std::future_status::ready);
    service.session->Cancel();
    EXPECT_FALSE(service.relay.WaitDrained(20ms));
    releaseOnExit.Complete();
    ASSERT_EQ(rejected.wait_for(1s), std::future_status::ready);
    const auto canonical = rejected.get();
    if (!canonical.has_value()) {
        FAIL() << "已领取政策权的握手拒绝应保留规范化报告";
    }
    ASSERT_EQ(completed.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(completed.get(), *canonical);
    EXPECT_EQ(canonical->Code(), ExecutionCode::kUnavailable);
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(result.get().IsSucceeded());
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_EQ(policies->load(), 1);
    EXPECT_EQ(notifications->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, DirectlyTransfersCompleteLargeInputAndResultExactlyOnce)
{
    const std::string bytes(2 * payload::kChunkBytes + 17, 's');
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, bytes.size());
    Completion completion;
    auto result = completion.outcome->get_future();
    auto calls = std::make_shared<std::atomic<int>>(0);
    ExecutorService service(*m_consumer, context, Echo(context, calls));
    TestListener listener(service);
    auto session = Send(listener.Endpoint(), context, bytes, completion.Callbacks());
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    auto& success = std::get<TaskSuccess>(outcome.value);
    EXPECT_FALSE(success.result.IsMemory());
    auto received = std::move(success.result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(received));
    EXPECT_EQ(std::get<std::string>(received), bytes);
    EXPECT_EQ(calls->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_GT(m_consumerBudget->Snapshot().rejectedRequests, 0U);
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
    EXPECT_EQ(m_sourceFiles->UsedSize(), 0U);
    EXPECT_EQ(m_consumerFiles->UsedSize(), 0U);
    EXPECT_EQ(m_sourceBudget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_consumerBudget->Snapshot().usedBytes, 0U);
}

TEST_F(DirectDeliveryStreamTest, ReceiverRejectsUnspecifiedBoundEncodingBeforeExecution)
{
    auto consumer = DeliveryContract(GenerateUuidV4(), m_instance, 2);

    consumer.inputEncoding = PayloadEncoding::kUnspecified;
    auto calls = std::make_shared<std::atomic<int>>(0);
    brpc::Controller controller;
    EXPECT_THROW(m_consumer->Accept(controller, consumer, Echo(consumer, calls)), std::invalid_argument);
    EXPECT_EQ(calls->load(), 0);
    EXPECT_EQ(m_consumer->Snapshot().sessions, 0U);
    EXPECT_EQ(m_consumer->Snapshot().receivers, 0U);
}

TEST_F(DirectDeliveryStreamTest, SourceRejectsResultFromAnotherInstance)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto calls = std::make_shared<std::atomic<int>>(0);
    ExecutorService service(*m_consumer, context, Echo(context, calls, true));
    TestListener listener(service);
    auto session = Send(listener.Endpoint(), context, "{}", completion.Callbacks());
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_FALSE(result.get().IsSucceeded());
    EXPECT_EQ(calls->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
}

class CorruptResultConsumer final : public brpc::StreamInputHandler
{
public:
    enum class ResponseKind
    {
        kShortResult,
        kWrongInstance,
        kWrongEncoding,
        kWrongReportLength,
        kMalformedFailure,
        kFragmentedFailure,
        kRepeatedFailure,
        kSilent,
        kCloseBeforeResult
    };
    explicit CorruptResultConsumer(TaskStreamContract context, ResponseKind kind = ResponseKind::kShortResult)
        : m_context(std::move(context))
        , m_kind(kind)
    {
    }
    int on_received_messages(brpc::StreamId stream, butil::IOBuf* const packets[], std::size_t count) override
    {
        for (std::size_t index = 0; index < count; ++index) {
            const auto bytes = packets[index]->to_string();
            if (bytes.empty() || bytes.front() != 1) {
                continue;
            }
            rpc::task::TaskStreamFrame frame;
            if (!frame.ParseFromArray(bytes.data() + 1, static_cast<int>(bytes.size() - 1))) {
                continue;
            }
            if (frame.has_result_received() && frame.result_received()) {
                ++acknowledgements;
            }
            if (frame.has_input_finished() && frame.input_finished()) {
                rpc::task::TaskStreamFrame accepted;
                accepted.set_input_accepted(true);
                Write(stream, std::move(accepted));
                inputAccepted.set_value();
                if (m_kind == ResponseKind::kCloseBeforeResult) {
                    brpc::StreamClose(stream);
                    continue;
                }
                if (m_kind == ResponseKind::kSilent) {
                    continue;
                }
                if (m_kind == ResponseKind::kMalformedFailure) {
                    rpc::task::TaskStreamFrame outcome;
                    outcome.mutable_outcome()->set_request_id(m_context.request.requestId);
                    outcome.mutable_outcome()->mutable_error()->set_code(
                        rpc::execution::ExecutionError::CODE_UNSPECIFIED
                    );
                    outcome.mutable_outcome()->mutable_error()->set_message("模拟非法下游失败报告");
                    Write(stream, std::move(outcome));
                    continue;
                }
                if (m_kind == ResponseKind::kRepeatedFailure) {
                    rpc::task::TaskStreamFrame outcome;
                    protocol::WriteTaskReport(
                        m_context.request.requestId,
                        TaskReport::Failed(ExecutionCode::kTransportFailure, "原始下游失败"), outcome.mutable_outcome()
                    );
                    Write(stream, outcome);
                    Write(stream, std::move(outcome));
                    continue;
                }
                if (m_kind == ResponseKind::kFragmentedFailure) {
                    rpc::task::TaskStreamFrame outcome;
                    protocol::WriteTaskReport(
                        m_context.request.requestId,
                        {execution_contract::ExecutionFailure{
                             ExecutionCode::kExecutionFailed, std::string(protocol::kMaxDiagnosticBytes, 'd'),
                             std::nullopt, execution_contract::ExecutionFact::kMayContinue
                         },
                         "分片控制帧失败"},
                        outcome.mutable_outcome()
                    );
                    Write(stream, std::move(outcome));
                    continue;
                }
                rpc::task::TaskStreamFrame header;
                header.mutable_result()->set_length(2);
                Write(stream, std::move(header));
                butil::IOBuf body;
                const unsigned char dataTag = 0;
                body.append(&dataTag, 1);
                const auto bodySize = m_kind == ResponseKind::kShortResult ? 1U : 2U;
                body.append("{}", bodySize);
                if (brpc::StreamWrite(stream, body) != 0) {
                    ++writeFailures;
                }
                rpc::task::TaskStreamFrame outcome;
                auto receipt = execution_contract::ExecutionReceipt{
                    m_context.selection.release, m_context.selection.operation, m_context.pluginInstanceId
                };
                if (m_kind == ResponseKind::kWrongInstance) {
                    receipt.pluginInstanceId = GenerateUuidV4();
                }
                const auto encoding =
                    m_kind == ResponseKind::kWrongEncoding ? PayloadEncoding::kBinary : m_context.outputEncoding;
                const auto reportSize = m_kind == ResponseKind::kWrongReportLength ? 3U : 2U;
                protocol::WriteTaskReport(
                    m_context.request.requestId, {TaskDelivered{encoding, reportSize, receipt}, "模拟损坏结果"},
                    outcome.mutable_outcome()
                );
                Write(stream, std::move(outcome));
            }
        }
        return 0;
    }
    void on_idle_timeout(brpc::StreamId stream) override { brpc::StreamClose(stream); }
    void on_closed(brpc::StreamId) override { closed.set_value(); }
    std::promise<void> closed;
    std::promise<void> inputAccepted;
    std::atomic<int> acknowledgements{0};
    std::atomic<int> writeFailures{0};

private:
    void Write(brpc::StreamId stream, rpc::task::TaskStreamFrame frame)
    {
        const unsigned char controlTag = 1;
        butil::IOBuf packet;
        packet.append(&controlTag, 1);
        const auto bytes = frame.SerializeAsString();
        if (m_kind == ResponseKind::kFragmentedFailure) {
            // 独立用户块避免 append 将短片段合并；网络侧仍是一条完整控制消息。
            const auto middle = bytes.size() / 2;
            auto first = std::make_unique<std::string>(bytes.substr(0, middle));
            auto second = std::make_unique<std::string>(bytes.substr(middle));
            for (auto* fragment : {first.get(), second.get()}) {
                if (packet.append_user_data(fragment->data(), fragment->size(), [fragment](void*) {
                        delete fragment;
                    }) != 0) {
                    ++writeFailures;
                    return;
                }
                if (fragment == first.get()) {
                    first.release();
                } else {
                    second.release();
                }
            }
            EXPECT_EQ(packet.backing_block_num(), 3U);
        } else {
            packet.append(bytes);
        }
        if (brpc::StreamWrite(stream, packet) != 0) {
            ++writeFailures;
        }
    }
    TaskStreamContract m_context;
    ResponseKind m_kind;
};

class CorruptResultService final : public test_stream::StreamTestService
{
public:
    explicit CorruptResultService(CorruptResultConsumer& consumer)
        : m_consumer(consumer)
    {
        closed = consumer.closed.get_future().share();
    }
    ~CorruptResultService() override
    {
        if (stream != brpc::INVALID_STREAM_ID) {
            brpc::StreamClose(stream);
            test::RequireTestDrain(closed.wait_for(2s) == std::future_status::ready, "损坏结果测试流");
        }
    }
    void Open(
        google::protobuf::RpcController* raw, const test_stream::OpenRequest*, test_stream::OpenResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        brpc::StreamOptions options;
        options.handler = &m_consumer;
        response->set_accepted(brpc::StreamAccept(&stream, *static_cast<brpc::Controller*>(raw), &options) == 0);
    }
    brpc::StreamId stream = brpc::INVALID_STREAM_ID;
    std::shared_future<void> closed;

private:
    CorruptResultConsumer& m_consumer;
};

TEST_F(DirectDeliveryStreamTest, SourceRejectsShortResultWithoutCompleteDeliveryAcknowledgement)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    Completion completion;
    auto result = completion.outcome->get_future();
    CorruptResultConsumer consumer(context);
    CorruptResultService service(consumer);
    TestListener listener(service);
    auto session = Send(listener.Endpoint(), context, "{}", completion.Callbacks());
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_FALSE(result.get().IsSucceeded());
    brpc::StreamClose(service.stream);
    EXPECT_EQ(service.closed.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(consumer.acknowledgements.load(), 0);
    EXPECT_EQ(consumer.writeFailures.load(), 0);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, CompleteBodyStillRequiresTheFrozenReceiptEncodingAndActualReportLength)
{
    for (const auto kind :
         {CorruptResultConsumer::ResponseKind::kWrongInstance, CorruptResultConsumer::ResponseKind::kWrongEncoding,
          CorruptResultConsumer::ResponseKind::kWrongReportLength}) {
        SCOPED_TRACE(static_cast<int>(kind));
        const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
        Completion completion;
        auto result = completion.outcome->get_future();
        CorruptResultConsumer consumer(context, kind);
        CorruptResultService service(consumer);
        TestListener listener(service);
        auto session = Send(listener.Endpoint(), context, "{}", completion.Callbacks());
        ASSERT_TRUE(session);
        ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
        EXPECT_FALSE(result.get().IsSucceeded());
        EXPECT_TRUE(m_source->WaitDrained(2s));
        EXPECT_EQ(service.closed.wait_for(2s), std::future_status::ready);
        EXPECT_EQ(consumer.acknowledgements.load(), 0);
        EXPECT_EQ(completion.notifications->load(), 1);
        EXPECT_EQ(m_sourceFiles->UsedSize(), 0U);
    }
}

TEST_F(DirectDeliveryStreamTest, LocalReportRejectionNeverAcknowledgesRemoteDelivery)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    Completion completion;
    auto result = completion.outcome->get_future();
    CorruptResultConsumer consumer(context, CorruptResultConsumer::ResponseKind::kMalformedFailure);
    CorruptResultService service(consumer);
    TestListener listener(service);
    auto receipts = std::make_shared<std::atomic<int>>(0);
    auto callbacks = completion.Callbacks();
    callbacks.resultReceived = [receipts](TaskReport) { ++*receipts; };
    auto session = Send(listener.Endpoint(), context, "{}", std::move(callbacks));
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto rejected = result.get();
    EXPECT_EQ(rejected.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(rejected.ExecutionMayContinue());
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_EQ(service.closed.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(consumer.acknowledgements.load(), 0);
    EXPECT_EQ(receipts->load(), 0);
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_EQ(m_sourceFiles->UsedSize(), 0U);
}

TEST_F(DirectDeliveryStreamTest, BareRemoteCloseUsesSourceFailurePolicyAndReleasesItsTail)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    CorruptResultConsumer consumer(context, CorruptResultConsumer::ResponseKind::kCloseBeforeResult);
    CorruptResultService service(consumer);
    TestListener listener(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto classified = std::make_shared<std::atomic<int>>(0);
    auto closures = std::make_shared<std::atomic<int>>(0);
    auto capture = std::make_shared<int>(17);
    std::weak_ptr<int> tail = capture;
    auto callbacks = completion.Callbacks();
    callbacks.classifyFailure = [classified, capture](TaskReport report) {
        EXPECT_EQ(*capture, 17);
        EXPECT_EQ(report.Code(), ExecutionCode::kTransportFailure);
        ++*classified;
        return TaskReport::Failed(ExecutionCode::kInstanceMismatch, "来源政策已核对失联实例");
    };
    callbacks.closed = [closures] { ++*closures; };
    auto session = Send(listener.Endpoint(), context, "{}", std::move(callbacks));
    capture.reset();
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_EQ(classified->load(), 1);
    EXPECT_EQ(closures->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_TRUE(tail.expired());
}

TEST_F(DirectDeliveryStreamTest, CancelClaimsCauseBeforePolicyAndIgnoresLateCloseOrHandshakeFailure)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    CorruptResultConsumer consumer(context, CorruptResultConsumer::ResponseKind::kSilent);
    auto accepted = consumer.inputAccepted.get_future();
    CorruptResultService service(consumer);
    TestListener listener(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto classified = std::make_shared<std::atomic<int>>(0);
    auto transportFailures = std::make_shared<std::atomic<int>>(0);
    auto entered = std::make_shared<std::promise<void>>();
    auto policyEntered = entered->get_future();
    std::promise<void> release;
    const auto allowed = release.get_future().share();
    auto callbacks = completion.Callbacks();
    callbacks.classifyFailure = [classified, transportFailures, entered, allowed](TaskReport report) {
        if (report.Code() == ExecutionCode::kTransportFailure) {
            ++*transportFailures;
        }
        if (++*classified == 1) {
            entered->set_value();
            allowed.wait();
        }
        return report;
    };
    auto session = Send(listener.Endpoint(), context, "{}", std::move(callbacks));
    ASSERT_TRUE(session);
    ASSERT_EQ(accepted.wait_for(2s), std::future_status::ready);
    auto cancellation = std::async(std::launch::async, [session] { session->Cancel(); });
    ReleaseOnExit releaseOnExit{release};
    ASSERT_EQ(policyEntered.wait_for(2s), std::future_status::ready);
    brpc::StreamClose(service.stream);
    session->FailHandshake("迟到的握手失败不能覆盖取消");
    EXPECT_FALSE(m_source->WaitDrained(20ms));
    releaseOnExit.Complete();
    cancellation.get();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kCancelled);
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_EQ(classified->load(), 1);
    EXPECT_EQ(transportFailures->load(), 0);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, ThrowingSourceFailurePolicyPreservesOriginalBareCloseFailure)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    CorruptResultConsumer consumer(context, CorruptResultConsumer::ResponseKind::kCloseBeforeResult);
    CorruptResultService service(consumer);
    TestListener listener(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto classified = std::make_shared<std::atomic<int>>(0);
    auto callbacks = completion.Callbacks();
    callbacks.classifyFailure = [classified](TaskReport) -> TaskReport {
        ++*classified;
        throw std::runtime_error("模拟来源政策异常");
    };
    auto session = Send(listener.Endpoint(), context, "{}", std::move(callbacks));
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTransportFailure);
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_EQ(classified->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, FailedDeliveryHandshakeReleasesCaptureAndAllStreamResources)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    RejectedService service;
    TestListener listener(service);
    auto capture = std::make_shared<int>(0);
    std::weak_ptr<int> released = capture;
    Completion completion;
    auto callbacks = completion.Callbacks();
    callbacks.complete = [capture, done = completion.Done()](TaskOutcome outcome) {
        ++*capture;
        done(std::move(outcome));
    };
    auto session = Send(listener.Endpoint(), context, "{}", std::move(callbacks));
    capture.reset();
    ASSERT_TRUE(session);
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_TRUE(released.expired());
    const auto snapshot = m_source->Snapshot();
    EXPECT_EQ(snapshot.sessions, 0U);
    EXPECT_EQ(snapshot.receivers, 0U);
    EXPECT_EQ(snapshot.outgoingSize, 0U);
}

TEST_F(DirectDeliveryStreamTest, ClosedSessionsReleaseBothRoleCapturesAfterAcknowledgementTail)
{
    const auto contract = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    auto capture = std::make_shared<int>(7);
    std::weak_ptr<int> released = capture;
    Completion completion;
    auto result = completion.outcome->get_future();
    auto received = std::make_shared<std::promise<void>>();
    auto receiving = received->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    auto sourceCallbacks = completion.Callbacks();
    sourceCallbacks.complete = [capture, done = completion.Done()](TaskOutcome outcome) {
        EXPECT_EQ(*capture, 7);
        done(std::move(outcome));
    };
    sourceCallbacks.resultReceived = [received, allowed](TaskReport) {
        received->set_value();
        allowed.wait();
    };
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto executorCallbacks = Echo(contract, calls);
    executorCallbacks.resultReady = [capture](TaskReport report) {
        EXPECT_EQ(*capture, 7);
        EXPECT_TRUE(report.IsSucceeded());
    };
    executorCallbacks.closed = [capture] { EXPECT_EQ(*capture, 7); };
    ExecutorService service(*m_consumer, contract, std::move(executorCallbacks));
    TestListener listener(service);
    ReleaseOnExit releaseOnExit{release};
    auto session = Send(listener.Endpoint(), contract, "{}", std::move(sourceCallbacks));
    capture.reset();
    ASSERT_TRUE(session);
    ASSERT_EQ(receiving.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(released.expired());
    EXPECT_FALSE(m_source->WaitDrained(10ms));
    EXPECT_FALSE(m_consumer->WaitDrained(10ms));
    releaseOnExit.Complete();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
    EXPECT_TRUE(service.retainedSession);
    EXPECT_TRUE(session);
    EXPECT_TRUE(released.expired());
    EXPECT_EQ(calls->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, ExecutorCloseAfterSendingTheTerminalPreservesTheOriginalReportAndReceivedValue)
{
    const auto contract = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto received = std::make_shared<std::promise<void>>();
    auto receiving = received->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    auto sourceCallbacks = completion.Callbacks();
    sourceCallbacks.resultReceived = [received, allowed](TaskReport) {
        received->set_value();
        allowed.wait();
    };
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto reports = std::make_shared<std::atomic<int>>(0);
    auto executorCallbacks = Echo(contract, calls);
    executorCallbacks.resultReady = [reports](TaskReport report) {
        ++*reports;
        EXPECT_TRUE(report.IsSucceeded());
    };
    ExecutorService service(*m_consumer, contract, std::move(executorCallbacks));
    TestListener listener(service);
    ReleaseOnExit releaseOnExit{release};
    auto session = Send(listener.Endpoint(), contract, "{}", std::move(sourceCallbacks));
    ASSERT_TRUE(session);
    ASSERT_EQ(receiving.wait_for(2s), std::future_status::ready);
    m_consumer->Close();
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
    EXPECT_EQ(reports->load(), 1);
    EXPECT_EQ(result.wait_for(20ms), std::future_status::timeout);
    releaseOnExit.Complete();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_TRUE(m_source->WaitDrained(2s));
}

TEST_F(DirectDeliveryStreamTest, SourceReceiptObserverCanCancelWithoutReplacingTheCommittedResult)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    auto calls = std::make_shared<std::atomic<int>>(0);
    ExecutorService service(*m_consumer, context, Echo(context, calls));
    TestListener listener(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    std::promise<std::function<void()>> cancellation;
    const auto cancel = cancellation.get_future().share();
    auto received = std::make_shared<std::atomic<int>>(0);
    auto callbacks = completion.Callbacks();
    callbacks.resultReceived = [cancel, received](TaskReport report) {
        EXPECT_TRUE(report.IsSucceeded());
        ++*received;
        cancel.get()();
    };
    auto session = Send(listener.Endpoint(), context, "{}", std::move(callbacks));
    ASSERT_TRUE(session);
    cancellation.set_value(session->Cancellation());
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded());
    auto& body = std::get<TaskSuccess>(outcome.value).result;
    EXPECT_EQ(std::get<std::string>(std::move(body).TakeBytes(2)), "{}");
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
    EXPECT_EQ(received->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, ConcurrentResultAndCancellationKeepReceiptAndCompletionConsistent)
{
    constexpr std::size_t kAttempts = 32;
    const std::string bytes(64 * 1024, 'r');
    for (std::size_t attempt = 0; attempt < kAttempts; ++attempt) {
        SCOPED_TRACE(attempt);
        const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
        std::promise<TaskDone> execution;
        auto entered = execution.get_future();
        TaskStreamExecutorCallbacks executorCallbacks;
        executorCallbacks.execute = [&execution](TaskRequest, TaskDone done) { execution.set_value(std::move(done)); };
        ExecutorService service(*m_consumer, context, std::move(executorCallbacks));
        TestListener listener(service);
        Completion completion;
        auto result = completion.outcome->get_future();
        auto received = std::make_shared<std::atomic<int>>(0);
        auto callbacks = completion.Callbacks();
        callbacks.resultReceived = [received](TaskReport) { ++*received; };
        auto session = Send(listener.Endpoint(), context, "{}", std::move(callbacks));
        ASSERT_TRUE(session);
        ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
        auto done = entered.get();
        std::promise<void> start;
        const auto ready = start.get_future().share();
        auto cancellation = std::async(std::launch::async, [ready, session] {
            ready.wait();
            session->Cancel();
        });
        auto completionTask = std::async(std::launch::async, [ready, done = std::move(done), context, &bytes] {
            ready.wait();
            done(TaskOutcome::Succeeded(
                context.outputEncoding, payload::Payload(bytes), std::string(4096, 'm'),
                {context.selection.release, context.selection.operation, context.pluginInstanceId}
            ));
        });
        start.set_value();
        cancellation.get();
        completionTask.get();
        ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
        const auto outcome = result.get();
        EXPECT_TRUE(outcome.IsSucceeded() || outcome.Code() == ExecutionCode::kCancelled);
        ASSERT_TRUE(m_source->WaitDrained(2s));
        ASSERT_TRUE(m_consumer->WaitDrained(2s));
        EXPECT_EQ(received->load(), outcome.IsSucceeded() ? 1 : 0);
        EXPECT_EQ(completion.notifications->load(), 1);
    }
}

TEST_F(DirectDeliveryStreamTest, CompleteAcknowledgementAndRealCloseNotifyOnceDespiteCallbackExceptions)
{
    auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto callbacks = Echo(context, calls);
    auto confirmations = std::make_shared<std::atomic<int>>(0);
    auto closures = std::make_shared<std::atomic<int>>(0);
    auto acknowledged = std::make_shared<std::promise<void>>();
    auto acknowledgement = acknowledged->get_future();
    callbacks.resultConfirmed = [confirmations, acknowledged] {
        if (++*confirmations == 1) {
            acknowledged->set_value();
        }
        throw std::runtime_error("模拟确认通知异常");
    };
    callbacks.closed = [closures] {
        ++*closures;
        throw std::runtime_error("模拟通信尾部通知异常");
    };
    Completion completion;
    auto result = completion.outcome->get_future();
    ExecutorService service(*m_consumer, context, std::move(callbacks));
    TestListener listener(service);
    auto session = Send(listener.Endpoint(), context, "{}", completion.Callbacks());
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    ASSERT_EQ(acknowledgement.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
    EXPECT_EQ(confirmations->load(), 1);
    EXPECT_EQ(closures->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, CompleteAcknowledgementAfterExecutionDeadlinePreservesSentResultMetadata)
{
    auto executor = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    executor.request.deadline = Clock::now() + 200ms;
    const auto executionDeadline = executor.request.deadline;
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto executorCallbacks = Echo(executor, calls);
    auto ready = std::make_shared<std::atomic<int>>(0);
    auto failedMetadata = std::make_shared<std::atomic<int>>(0);
    auto readyBeforeDeadline = std::make_shared<std::atomic<bool>>(false);
    auto confirmed = std::make_shared<std::promise<void>>();
    auto confirmation = confirmed->get_future();
    executorCallbacks.resultReady = [ready, failedMetadata, readyBeforeDeadline, executionDeadline](TaskReport report) {
        ++*ready;
        if (report.IsSucceeded()) {
            readyBeforeDeadline->store(Clock::now() < executionDeadline);
        } else {
            ++*failedMetadata;
        }
    };
    executorCallbacks.resultConfirmed = [confirmed] { confirmed->set_value(); };

    auto source = executor;
    source.request.deadline = Clock::now() + 2s;
    Completion completion;
    auto sourceCallbacks = completion.Callbacks();
    sourceCallbacks.resultReceived = [executionDeadline](TaskReport) {
        // 跨过执行期限后再等待一次20ms空闲轮询，确保检查等待确认状态；
        // 仍处于既有50ms确认尾部内，不延长执行期限或结果发送窗口。
        std::promise<void> deadline;
        deadline.get_future().wait_until(executionDeadline + 25ms);
    };
    auto result = completion.outcome->get_future();
    ExecutorService service(*m_consumer, executor, std::move(executorCallbacks));
    TestListener listener(service);
    auto session = Send(listener.Endpoint(), source, "{}", std::move(sourceCallbacks));
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    ASSERT_TRUE(result.get().IsSucceeded());
    ASSERT_EQ(confirmation.wait_for(1s), std::future_status::ready);
    EXPECT_TRUE(m_consumer->WaitDrained(1s));
    EXPECT_TRUE(readyBeforeDeadline->load());
    EXPECT_EQ(ready->load(), 1);
    EXPECT_EQ(failedMetadata->load(), 0);
    EXPECT_EQ(calls->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, RepeatedCancellationCannotRefreshAnEnteredTimeoutDrainDeadline)
{
    auto executor = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    executor.request.deadline = Clock::now() + 200ms;
    auto timeoutObserved = std::make_shared<std::promise<void>>();
    auto timedOut = timeoutObserved->get_future();
    std::promise<void> resumeFailure;
    auto failureMayReturn = resumeFailure.get_future().share();
    auto reports = std::make_shared<std::atomic<int>>(0);
    TaskStreamExecutorCallbacks executorCallbacks;
    executorCallbacks.execute = [](TaskRequest, TaskDone) {};
    executorCallbacks.resultReady = [timeoutObserved, failureMayReturn, reports](TaskReport report) {
        EXPECT_EQ(report.Code(), ExecutionCode::kTimeout);
        if (++*reports == 1) {
            timeoutObserved->set_value();
            // Fail 已领取 Open→Failing，阻住通知尾部以精确安排随后发生的取消。
            failureMayReturn.wait();
        }
    };
    ExecutorService service(*m_consumer, executor, std::move(executorCallbacks));
    TestListener listener(service);
    auto source = executor;
    source.request.deadline = Clock::now() + 3s;
    Completion completion;
    auto result = completion.outcome->get_future();
    std::promise<void> releaseAcknowledgement;
    auto acknowledgementMayReturn = releaseAcknowledgement.get_future().share();
    auto callbacks = completion.Callbacks();
    callbacks.resultReceived = [acknowledgementMayReturn](TaskReport) { acknowledgementMayReturn.wait(); };
    ReleaseOnExit releaseFailureOnExit{resumeFailure};
    ReleaseOnExit releaseAcknowledgementOnExit{releaseAcknowledgement};
    auto session = Send(listener.Endpoint(), source, "{}", std::move(callbacks));
    ASSERT_TRUE(session);
    ASSERT_EQ(timedOut.wait_for(2s), std::future_status::ready);
    ASSERT_TRUE(service.retainedSession);
    auto stop = std::make_shared<std::atomic<bool>>(false);
    auto cancellationStarted = std::make_shared<std::promise<void>>();
    auto started = cancellationStarted->get_future();
    auto cancelling =
        std::async(std::launch::async, [executorSession = service.retainedSession, stop, cancellationStarted] {
            executorSession->Cancel();
            cancellationStarted->set_value();
            while (!stop->load()) {
                std::this_thread::sleep_for(1ms);
                executorSession->Cancel();
            }
        });
    test::ScopeExit stopCancellation([&] {
        stop->store(true);
        test::RequireTestDrain(cancelling.wait_for(1s) == std::future_status::ready, "重复取消的测试发起者");
        cancelling.get();
    });
    ASSERT_EQ(started.wait_for(1s), std::future_status::ready);
    releaseFailureOnExit.Complete();
    // ACK 始终未放行，重复取消仍在运行；只能依靠首次失败建立的有限期限排空。
    EXPECT_TRUE(m_consumer->WaitDrained(250ms));
    stopCancellation.Run();
    releaseAcknowledgementOnExit.Complete();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(reports->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_TRUE(m_source->WaitDrained(2s));
}

class DirectRelay final : public test_stream::StreamTestService
{
public:
    DirectRelay(TaskStreamContract contract, std::string endpoint)
        : contract(std::move(contract))
        , endpoint(std::move(endpoint))
    {
    }
    ~DirectRelay() override
    {
        relay.Close();
        test::RequireTestDrain(relay.WaitDrained(2s), "直接中转测试流");
    }
    void Open(
        google::protobuf::RpcController* raw, const test_stream::OpenRequest*, test_stream::OpenResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        auto installed = callbacks;
        installed.complete = [this](TaskReport report) {
            if (++reports == 1)
                delivery.set_value(std::move(report));
            throw std::runtime_error("模拟原交付通知异常");
        };
        std::string error;
        const auto size =
            TaskStream::ReadInputSize(*static_cast<brpc::Controller*>(raw), contract.request.maxInputSize, error);
        if (!size) {
            raw->SetFailed(error);
            return;
        }
        contract.request.inputSize = *size;
        session = relay.Accept(*static_cast<brpc::Controller*>(raw), contract, std::move(installed));
        if (session && observer) {
            EXPECT_TRUE(session->ObserveDelivery(std::move(observer)));
        }
        brpc::Channel channel;
        Connect(channel, endpoint);
        brpc::Controller downstream;
        downstream.set_timeout_ms(3000);
        test_stream::OpenRequest request;
        test_stream::OpenResponse accepted;
        if (session && session->Bind(downstream)) {
            test_stream::StreamTestService_Stub stub(&channel);
            stub.Open(&downstream, &request, &accepted, nullptr);
        }
        const bool connected = session && !downstream.Failed() && accepted.accepted() &&
                               session->BindContract(contract) && session->ConfirmHandshake();
        response->set_accepted(connected);
        if (!connected && session)
            session->Cancel();
    }
    TaskStreamContract contract;
    std::string endpoint;
    TaskRelayCallbacks callbacks;
    TaskRelay relay;
    std::shared_ptr<TaskRelay::Session> session;
    std::promise<TaskReport> delivery;
    std::atomic<int> reports{0};
    TaskReportDone observer;
};

TEST_F(DirectDeliveryStreamTest, RelayForwardsBoundedInputAndReportsOnlyCompleteResultAcknowledgement)
{
    const std::string bytes(2 * payload::kChunkBytes + 31, 'r');
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, bytes.size());
    auto calls = std::make_shared<std::atomic<int>>(0);
    ExecutorService executor(*m_consumer, context, Echo(context, calls));
    TestListener consumer(executor);
    DirectRelay service(context, consumer.Endpoint());
    auto observers = std::make_shared<std::atomic<int>>(0);
    auto observed = std::make_shared<std::promise<void>>();
    auto observation = observed->get_future();
    auto capture = std::make_shared<int>(1);
    std::weak_ptr<int> observerTail = capture;
    service.observer = [observers, observed, capture](TaskReport report) {
        EXPECT_TRUE(report.IsSucceeded());
        ++*observers;
        EXPECT_EQ(*capture, 1);
        observed->set_value();
    };
    capture.reset();
    auto report = service.delivery.get_future();
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto source = Send(relay.Endpoint(), context, bytes, completion.Callbacks());
    ASSERT_TRUE(source);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_FALSE(std::get<TaskSuccess>(outcome.value).result.IsMemory());
    auto received = std::move(std::get<TaskSuccess>(outcome.value).result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(received));
    EXPECT_EQ(std::get<std::string>(received), bytes);
    ASSERT_EQ(report.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(report.get().IsSucceeded());
    ASSERT_EQ(observation.wait_for(3s), std::future_status::ready);
    EXPECT_EQ(service.reports.load(), 1);
    EXPECT_EQ(observers->load(), 1);
    EXPECT_EQ(calls->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    service.relay.Close();
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
    EXPECT_EQ(m_sourceFiles->UsedSize(), 0U);
    EXPECT_EQ(m_consumerFiles->UsedSize(), 0U);
    EXPECT_EQ(m_sourceBudget->Snapshot().usedBytes, 0U);
    EXPECT_EQ(m_consumerBudget->Snapshot().usedBytes, 0U);
    EXPECT_TRUE(observerTail.expired());
    EXPECT_FALSE(service.session->ObserveDelivery([](TaskReport) {}));
    const auto snapshot = service.relay.Snapshot();
    EXPECT_EQ(snapshot.receivers, 0U);
    EXPECT_EQ(snapshot.outgoingSize, 0U);
}

TEST_F(DirectDeliveryStreamTest, ClosedExecutorWithALegalTerminalHasABoundedReceiptTailWithoutFalseRetirement)
{
    const auto contract = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    auto calls = std::make_shared<std::atomic<int>>(0);
    ExecutorService executor(*m_consumer, contract, Echo(contract, calls));
    TestListener consumer(executor);
    DirectRelay service(contract, consumer.Endpoint());
    auto falseRetirements = std::make_shared<std::atomic<int>>(0);
    auto receipts = std::make_shared<std::atomic<int>>(0);
    service.callbacks.classifyFailure = [falseRetirements](TaskReport report) {
        if (report.Code() == ExecutionCode::kTransportFailure || report.Code() == ExecutionCode::kInstanceMismatch) {
            ++*falseRetirements;
        }
        return report;
    };
    service.callbacks.resultReceived = [receipts](TaskReport) { ++*receipts; };
    auto delivery = service.delivery.get_future();
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto received = std::make_shared<std::promise<void>>();
    auto receiving = received->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    auto callbacks = completion.Callbacks();
    callbacks.resultReceived = [received, allowed](TaskReport) {
        received->set_value();
        allowed.wait();
    };
    ReleaseOnExit releaseOnExit{release};
    auto source = Send(relay.Endpoint(), contract, "{}", std::move(callbacks));
    ASSERT_TRUE(source);
    ASSERT_EQ(receiving.wait_for(2s), std::future_status::ready);
    ASSERT_TRUE(executor.retainedSession);
    executor.retainedSession->Cancel();
    EXPECT_TRUE(service.relay.WaitDrained(500ms));
    ASSERT_EQ(delivery.wait_for(500ms), std::future_status::ready);
    EXPECT_EQ(delivery.get().Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(falseRetirements->load(), 0);
    EXPECT_EQ(receipts->load(), 0);
    releaseOnExit.Complete();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_TRUE(m_source->WaitDrained(2s));
}

TEST_F(DirectDeliveryStreamTest, RelayRetainsTheAcceptedFailurePolicyAndCompletionDuringConcurrentCancellation)
{
    const auto contract = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    TaskStreamExecutorCallbacks execution;
    execution.execute = [](TaskRequest, TaskDone done) {
        done(TaskOutcome::Failed(ExecutionCode::kTransportFailure, "已接纳的原始失败"));
    };
    ExecutorService executor(*m_consumer, contract, std::move(execution));
    TestListener consumer(executor);
    DirectRelay service(contract, consumer.Endpoint());
    auto entered = std::make_shared<std::promise<void>>();
    auto classifying = entered->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    auto classifications = std::make_shared<std::atomic<int>>(0);
    auto receipts = std::make_shared<std::atomic<int>>(0);
    auto capture = std::make_shared<int>(7);
    std::weak_ptr<int> released = capture;
    service.callbacks.classifyFailure = [entered, allowed, classifications, capture](TaskReport report) {
        if (++*classifications == 1) {
            EXPECT_EQ(report.Code(), ExecutionCode::kTransportFailure);
            entered->set_value();
            allowed.wait();
        } else {
            ADD_FAILURE() << "取消或关闭不应重入已领取的原失败政策";
        }
        EXPECT_EQ(*capture, 7);
        std::get<execution_contract::ExecutionFailure>(report.value).code = ExecutionCode::kUnavailable;
        return report;
    };
    service.callbacks.resultReceived = [receipts](TaskReport) { ++*receipts; };
    auto delivery = service.delivery.get_future();
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    ReleaseOnExit releaseOnExit{release};
    auto source = Send(relay.Endpoint(), contract, "{}", completion.Callbacks());
    service.callbacks = {};
    capture.reset();
    ASSERT_TRUE(source);
    ASSERT_EQ(classifying.wait_for(2s), std::future_status::ready);
    ASSERT_TRUE(service.session);
    service.session->Cancel();
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kCancelled);
    EXPECT_EQ(delivery.wait_for(20ms), std::future_status::timeout);
    EXPECT_FALSE(service.relay.WaitDrained(10ms));
    EXPECT_FALSE(released.expired());
    releaseOnExit.Complete();
    ASSERT_EQ(delivery.wait_for(2s), std::future_status::ready);
    const auto original = delivery.get();
    EXPECT_EQ(original.Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(original.message, "已接纳的原始失败");
    EXPECT_EQ(classifications->load(), 1);
    EXPECT_EQ(receipts->load(), 0);
    EXPECT_EQ(service.reports.load(), 1);
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_TRUE(released.expired());
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(DirectDeliveryStreamTest, ClosedExecutorDuringFailureClassificationPreservesTheAcceptedFailure)
{
    const auto contract = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    TaskStreamExecutorCallbacks execution;
    execution.execute = [](TaskRequest, TaskDone done) {
        done(TaskOutcome::Failed(ExecutionCode::kTransportFailure, "已接纳的原始失败"));
    };
    ExecutorService executor(*m_consumer, contract, std::move(execution));
    TestListener consumer(executor);
    DirectRelay service(contract, consumer.Endpoint());
    auto entered = std::make_shared<std::promise<void>>();
    auto classifying = entered->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    auto policies = std::make_shared<std::atomic<int>>(0);
    auto receipts = std::make_shared<std::atomic<int>>(0);
    service.callbacks.classifyFailure = [entered, allowed, policies](TaskReport report) {
        if (++*policies == 1) {
            entered->set_value();
            allowed.wait();
        }
        std::get<execution_contract::ExecutionFailure>(report.value).code = ExecutionCode::kUnavailable;
        return report;
    };
    service.callbacks.resultReceived = [receipts](TaskReport report) {
        EXPECT_EQ(report.Code(), ExecutionCode::kUnavailable);
        ++*receipts;
    };
    auto delivery = service.delivery.get_future();
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    ReleaseOnExit releaseOnExit{release};
    auto source = Send(relay.Endpoint(), contract, "{}", completion.Callbacks());
    ASSERT_TRUE(source);
    ASSERT_EQ(classifying.wait_for(2s), std::future_status::ready);
    ASSERT_TRUE(executor.retainedSession);
    executor.retainedSession->Cancel();
    EXPECT_EQ(result.wait_for(10ms), std::future_status::timeout);
    releaseOnExit.Complete();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kUnavailable);
    ASSERT_EQ(delivery.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(delivery.get().Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(policies->load(), 1);
    EXPECT_EQ(receipts->load(), 1);
    EXPECT_EQ(service.reports.load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
}

TEST_F(DirectDeliveryStreamTest, ClosedExecutorWithAClassifiedFailureHasABoundedReceiptTailWithoutReclassification)
{
    const auto contract = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    TaskStreamExecutorCallbacks execution;
    execution.execute = [](TaskRequest, TaskDone done) {
        done(TaskOutcome::Failed(ExecutionCode::kTransportFailure, "已接纳的原始失败"));
    };
    ExecutorService executor(*m_consumer, contract, std::move(execution));
    TestListener consumer(executor);
    DirectRelay service(contract, consumer.Endpoint());
    auto entered = std::make_shared<std::promise<void>>();
    auto receiving = entered->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    auto policies = std::make_shared<std::atomic<int>>(0);
    auto receipts = std::make_shared<std::atomic<int>>(0);
    service.callbacks.classifyFailure = [policies](TaskReport report) {
        ++*policies;
        EXPECT_EQ(report.Code(), ExecutionCode::kTransportFailure);
        std::get<execution_contract::ExecutionFailure>(report.value).code = ExecutionCode::kUnavailable;
        return report;
    };
    service.callbacks.resultReceived = [receipts](TaskReport) { ++*receipts; };
    auto delivery = service.delivery.get_future();
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto callbacks = completion.Callbacks();
    callbacks.resultReceived = [entered, allowed](TaskReport report) {
        EXPECT_EQ(report.Code(), ExecutionCode::kUnavailable);
        entered->set_value();
        allowed.wait();
    };
    ReleaseOnExit releaseOnExit{release};
    auto source = Send(relay.Endpoint(), contract, "{}", std::move(callbacks));
    ASSERT_TRUE(source);
    ASSERT_EQ(receiving.wait_for(2s), std::future_status::ready);
    ASSERT_TRUE(executor.retainedSession);
    executor.retainedSession->Cancel();
    // 门控位于来源端，中转可真实处理自己的 on_closed 并建立首次50ms尾部。
    // 来源已接管规范化失败但尚未发ACK；无ACK只结束通信，不得再次分类或覆盖原失败。
    ASSERT_EQ(delivery.wait_for(500ms), std::future_status::ready);
    const auto report = delivery.get();
    EXPECT_EQ(report.Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(report.message, "已接纳的原始失败");
    EXPECT_TRUE(service.relay.WaitDrained(500ms));
    EXPECT_EQ(result.wait_for(0ms), std::future_status::timeout);
    EXPECT_EQ(policies->load(), 1);
    EXPECT_EQ(receipts->load(), 0);
    EXPECT_EQ(service.reports.load(), 1);
    releaseOnExit.Complete();
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(outcome.message, "已接纳的原始失败");
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
}

TEST_F(DirectDeliveryStreamTest, RepeatedRemoteFailureCannotRunTheRelayPolicyAgain)
{
    const auto contract = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    CorruptResultConsumer repeated(contract, CorruptResultConsumer::ResponseKind::kRepeatedFailure);
    CorruptResultService executor(repeated);
    TestListener consumer(executor);
    DirectRelay service(contract, consumer.Endpoint());
    auto classifications = std::make_shared<std::atomic<int>>(0);
    service.callbacks.classifyFailure = [classifications](TaskReport report) {
        ++*classifications;
        EXPECT_EQ(report.Code(), ExecutionCode::kTransportFailure);
        std::get<execution_contract::ExecutionFailure>(report.value).code = ExecutionCode::kUnavailable;
        return report;
    };
    auto delivery = service.delivery.get_future();
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto source = Send(relay.Endpoint(), contract, "{}", completion.Callbacks());
    ASSERT_TRUE(source);
    ASSERT_EQ(delivery.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(delivery.get().Code(), ExecutionCode::kUnavailable);
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(result.get().Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(classifications->load(), 1);
    EXPECT_EQ(service.reports.load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(m_source->WaitDrained(2s));
}

TEST_F(DirectDeliveryStreamTest, RelayAcknowledgementKeepsItsSuccessWhileTheReceiptObserverIsCancelled)
{
    const auto contract = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    auto calls = std::make_shared<std::atomic<int>>(0);
    ExecutorService executor(*m_consumer, contract, Echo(contract, calls));
    TestListener consumer(executor);
    DirectRelay service(contract, consumer.Endpoint());
    auto entered = std::make_shared<std::promise<void>>();
    auto receiving = entered->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    auto receipts = std::make_shared<std::atomic<int>>(0);
    auto classifications = std::make_shared<std::atomic<int>>(0);
    service.callbacks.resultReceived = [entered, allowed, receipts](TaskReport report) {
        EXPECT_TRUE(report.IsSucceeded());
        ++*receipts;
        entered->set_value();
        allowed.wait();
    };
    service.callbacks.classifyFailure = [classifications](TaskReport report) {
        ++*classifications;
        return report;
    };
    auto delivery = service.delivery.get_future();
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    ReleaseOnExit releaseOnExit{release};
    auto source = Send(relay.Endpoint(), contract, "{}", completion.Callbacks());
    ASSERT_TRUE(source);
    ASSERT_EQ(receiving.wait_for(2s), std::future_status::ready);
    ASSERT_TRUE(service.session);
    service.session->Cancel();
    EXPECT_EQ(delivery.wait_for(20ms), std::future_status::timeout);
    EXPECT_FALSE(service.relay.WaitDrained(10ms));
    releaseOnExit.Complete();
    ASSERT_EQ(delivery.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(delivery.get().IsSucceeded());
    ASSERT_EQ(result.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    EXPECT_EQ(receipts->load(), 1);
    EXPECT_EQ(classifications->load(), 0);
    EXPECT_EQ(service.reports.load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    EXPECT_EQ(calls->load(), 1);
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(m_source->WaitDrained(2s));
}

TEST_F(DirectDeliveryStreamTest, RelayNeverRewritesMalformedFailureIntoAConfirmedDelivery)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    CorruptResultConsumer corrupt(context, CorruptResultConsumer::ResponseKind::kMalformedFailure);
    CorruptResultService executor(corrupt);
    TestListener consumer(executor);
    DirectRelay service(context, consumer.Endpoint());
    auto classified = std::make_shared<std::atomic<int>>(0);
    auto received = std::make_shared<std::atomic<int>>(0);
    service.callbacks.classifyFailure = [classified](TaskReport report) {
        if (report.Code() == ExecutionCode::kInstanceMismatch)
            ++*classified;
        return report;
    };
    service.callbacks.resultReceived = [received](TaskReport) { ++*received; };
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto source = Send(relay.Endpoint(), context, "{}", completion.Callbacks());
    ASSERT_TRUE(source);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_FALSE(result.get().IsSucceeded());
    EXPECT_EQ(received->load(), 0);
    EXPECT_EQ(classified->load(), 0);
    EXPECT_EQ(corrupt.acknowledgements.load(), 0);
    service.relay.Close();
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    brpc::StreamClose(executor.stream);
    EXPECT_EQ(executor.closed.wait_for(2s), std::future_status::ready);
}

TEST_F(DirectDeliveryStreamTest, FragmentedFailureControlFramePreservesDiagnosticsThroughRelay)
{
    const auto context = DeliveryContract(GenerateUuidV4(), m_instance, 2);
    CorruptResultConsumer consumer(context, CorruptResultConsumer::ResponseKind::kFragmentedFailure);
    CorruptResultService executor(consumer);
    TestListener listener(executor);
    DirectRelay service(context, listener.Endpoint());
    TestListener relay(service);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto source = Send(relay.Endpoint(), context, "{}", completion.Callbacks());
    ASSERT_TRUE(source);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    const auto outcome = result.get();
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(outcome.message, "分片控制帧失败");
    EXPECT_EQ(
        std::get<execution_contract::ExecutionFailure>(outcome.value).diagnostics,
        std::string(protocol::kMaxDiagnosticBytes, 'd')
    );
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(m_source->WaitDrained(2s));
    EXPECT_EQ(executor.closed.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(consumer.acknowledgements.load(), 1);
    EXPECT_EQ(consumer.writeFailures.load(), 0);
    EXPECT_EQ(completion.notifications->load(), 1);
}
}  // namespace
}  // namespace dcp

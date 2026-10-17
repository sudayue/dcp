#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <brpc/stream.h>
#include <butil/iobuf.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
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
        m_source = std::make_unique<TaskStream>(TaskStreamOptions{m_sourceFiles});
        m_consumer = std::make_unique<TaskStream>(TaskStreamOptions{m_consumerFiles});
        m_instance = GenerateUuidV4();
    }
    void TearDown() override
    {
        m_source->Close();
        m_consumer->Close();
        EXPECT_TRUE(m_source->WaitDrained(2s));
        EXPECT_TRUE(m_consumer->WaitDrained(2s));
        m_source.reset();
        m_consumer.reset();
        m_sourceFiles.reset();
        m_consumerFiles.reset();
        std::filesystem::remove_all(m_directory);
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
    std::unique_ptr<TaskStream> m_source;
    std::unique_ptr<TaskStream> m_consumer;
    std::string m_instance;
};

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
        kMalformedFailure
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
            task::v12::TaskStreamFrame frame;
            if (!frame.ParseFromArray(bytes.data() + 1, static_cast<int>(bytes.size() - 1))) {
                continue;
            }
            if (frame.has_result_received() && frame.result_received()) {
                ++acknowledgements;
            }
            if (frame.has_input_finished() && frame.input_finished()) {
                task::v12::TaskStreamFrame accepted;
                accepted.set_input_accepted(true);
                Write(stream, std::move(accepted));
                if (m_kind == ResponseKind::kMalformedFailure) {
                    task::v12::TaskStreamFrame outcome;
                    outcome.mutable_outcome()->set_request_id(m_context.request.requestId);
                    outcome.mutable_outcome()->mutable_error()->set_code(
                        execution::v12::ExecutionError::CODE_UNSPECIFIED
                    );
                    outcome.mutable_outcome()->mutable_error()->set_message("模拟非法下游失败报告");
                    Write(stream, std::move(outcome));
                    continue;
                }
                task::v12::TaskStreamFrame header;
                header.mutable_result()->set_length(2);
                Write(stream, std::move(header));
                butil::IOBuf body;
                const unsigned char dataTag = 0;
                body.append(&dataTag, 1);
                body.append("{", 1);
                if (brpc::StreamWrite(stream, body) != 0) {
                    ++writeFailures;
                }
                task::v12::TaskStreamFrame outcome;
                const auto receipt = execution_contract::ExecutionReceipt{
                    m_context.selection.release, m_context.selection.operation, m_context.pluginInstanceId
                };
                protocol::v12::WriteTaskReport(
                    m_context.request.requestId, m_context.selection, m_context.outputEncoding,
                    m_context.pluginInstanceId, {TaskDelivered{m_context.outputEncoding, 2, receipt}, "模拟截断结果"},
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
    std::atomic<int> acknowledgements{0};
    std::atomic<int> writeFailures{0};

private:
    void Write(brpc::StreamId stream, task::v12::TaskStreamFrame frame)
    {
        const unsigned char controlTag = 1;
        butil::IOBuf packet;
        packet.append(&controlTag, 1);
        packet.append(frame.SerializeAsString());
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
            closed.wait();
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
    } releaseOnExit{release};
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
        EXPECT_TRUE(relay.WaitDrained(2s));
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
    auto capture = std::make_shared<int>(1);
    std::weak_ptr<int> observerTail = capture;
    service.observer = [observers, capture](TaskReport report) {
        EXPECT_TRUE(report.IsSucceeded());
        ++*observers;
        EXPECT_EQ(*capture, 1);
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
    auto received = std::move(std::get<TaskSuccess>(outcome.value).result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(received));
    EXPECT_EQ(std::get<std::string>(received), bytes);
    ASSERT_EQ(report.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(report.get().IsSucceeded());
    EXPECT_EQ(service.reports.load(), 1);
    EXPECT_EQ(observers->load(), 1);
    EXPECT_EQ(calls->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    service.relay.Close();
    EXPECT_TRUE(service.relay.WaitDrained(2s));
    EXPECT_TRUE(observerTail.expired());
    EXPECT_FALSE(service.session->ObserveDelivery([](TaskReport) {}));
    const auto snapshot = service.relay.Snapshot();
    EXPECT_EQ(snapshot.receivers, 0U);
    EXPECT_EQ(snapshot.outgoingSize, 0U);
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
}  // namespace
}  // namespace dcp

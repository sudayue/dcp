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
#include "task_execution_messages_v10.pb.h"
#include "task_stream_test.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using execution_contract::ExecutionCode;

TaskStreamContract SubscriptionContract(const std::string& id, const std::string& instance, std::size_t bytes)
{
    TaskStreamContract context;
    context.request.requestId = id;
    context.selection = {{"test.subscription", "1.0.0", std::string(64, 'a')}, "compute"};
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
            throw std::runtime_error("订阅流测试监听失败");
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
        throw std::runtime_error("订阅流测试通道失败");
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

class SourceService final : public test_stream::StreamTestService
{
public:
    SourceService(
        TaskStream& streams, TaskStreamContract context, std::string bytes, TaskStreamSourceCallbacks callbacks
    )
        : m_streams(streams)
        , m_context(std::move(context))
        , m_size(std::move(bytes))
        , m_callbacks(std::move(callbacks))
    {
    }
    void Open(
        google::protobuf::RpcController* raw, const test_stream::OpenRequest*, test_stream::OpenResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        auto session = m_streams.AcceptSource(
            *static_cast<brpc::Controller*>(raw), m_context, payload::Payload(std::move(m_size)), std::move(m_callbacks)
        );
        retainedSession = session;
        response->set_accepted(session != nullptr);
        // brpc 先交付订阅握手，再开放正文；源端不主动发起执行 RPC。
        guard.release()->Run();
        if (session) {
            session->StartInput();
            session->StartInput();
        }
    }
    std::shared_ptr<TaskStream::Session> retainedSession;

private:
    TaskStream& m_streams;
    TaskStreamContract m_context;
    std::string m_size;
    TaskStreamSourceCallbacks m_callbacks;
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

class SubscriptionStreamTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-subscription-" + GenerateUuidV4());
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
    std::shared_ptr<TaskStream::Session> Fetch(
        const std::string& endpoint, TaskStreamContract context, TaskStreamExecutorCallbacks callbacks
    )
    {
        brpc::Channel channel;
        Connect(channel, endpoint);
        brpc::Controller controller;
        auto session = m_consumer->CreateReceiver(controller, std::move(context), std::move(callbacks));
        if (!session) {
            return {};
        }
        test_stream::OpenRequest request;
        test_stream::OpenResponse response;
        test_stream::StreamTestService_Stub stub(&channel);
        stub.Open(&controller, &request, &response, nullptr);
        if (controller.Failed() || !response.accepted()) {
            session->FailHandshake("测试订阅握手拒绝");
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

TEST_F(SubscriptionStreamTest, ReverseSourceTransfersCompleteLargeInputAndResultExactlyOnce)
{
    const std::string bytes(2 * payload::kChunkBytes + 17, 's');
    const auto context = SubscriptionContract(GenerateUuidV4(), m_instance, bytes.size());
    Completion completion;
    auto result = completion.outcome->get_future();
    auto calls = std::make_shared<std::atomic<int>>(0);
    SourceService service(*m_source, context, bytes, completion.Callbacks());
    TestListener listener(service);
    auto session = Fetch(listener.Endpoint(), context, Echo(context, calls));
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

TEST_F(SubscriptionStreamTest, ReverseReceiverRejectsUnspecifiedBoundEncodingBeforeExecution)
{
    auto consumer = SubscriptionContract(GenerateUuidV4(), m_instance, 2);
    consumer.inputEncoding = PayloadEncoding::kUnspecified;
    auto calls = std::make_shared<std::atomic<int>>(0);
    brpc::Controller controller;
    EXPECT_THROW(m_consumer->CreateReceiver(controller, consumer, Echo(consumer, calls)), std::invalid_argument);
    EXPECT_EQ(calls->load(), 0);
    EXPECT_EQ(m_consumer->Snapshot().sessions, 0U);
    EXPECT_EQ(m_consumer->Snapshot().receivers, 0U);
}

TEST_F(SubscriptionStreamTest, ReverseSourceRejectsResultFromAnotherInstance)
{
    const auto context = SubscriptionContract(GenerateUuidV4(), m_instance, 2);
    Completion completion;
    auto result = completion.outcome->get_future();
    auto calls = std::make_shared<std::atomic<int>>(0);
    SourceService service(*m_source, context, "{}", completion.Callbacks());
    TestListener listener(service);
    auto session = Fetch(listener.Endpoint(), context, Echo(context, calls, true));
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
        kBadDigest,
        kMalformedFailure
    };
    explicit CorruptResultConsumer(TaskStreamContract context, ResponseKind kind = ResponseKind::kBadDigest)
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
            task::v10::TaskStreamFrame frame;
            if (!frame.ParseFromArray(bytes.data() + 1, static_cast<int>(bytes.size() - 1))) {
                continue;
            }
            if (frame.has_result_received() && frame.result_received()) {
                ++acknowledgements;
            }
            if (frame.has_input_finished() && frame.input_finished()) {
                task::v10::TaskStreamFrame accepted;
                accepted.set_input_accepted(true);
                Write(stream, std::move(accepted));
                if (m_kind == ResponseKind::kMalformedFailure) {
                    task::v10::TaskStreamFrame outcome;
                    outcome.mutable_outcome()->set_request_id(m_context.request.requestId);
                    outcome.mutable_outcome()->mutable_error()->set_code(
                        execution::v10::ExecutionError::CODE_UNSPECIFIED
                    );
                    outcome.mutable_outcome()->mutable_error()->set_message("模拟非法下游失败报告");
                    Write(stream, std::move(outcome));
                    continue;
                }
                task::v10::TaskStreamFrame header;
                header.mutable_result()->set_length(2);
                header.mutable_result()->set_sha256(std::string(64, '0'));
                Write(stream, std::move(header));
                butil::IOBuf body;
                const unsigned char dataTag = 0;
                body.append(&dataTag, 1);
                body.append("{}", 2);
                if (brpc::StreamWrite(stream, body) != 0) {
                    ++writeFailures;
                }
                task::v10::TaskStreamFrame outcome;
                const auto receipt = execution_contract::ExecutionReceipt{
                    m_context.selection.release, m_context.selection.operation, m_context.pluginInstanceId
                };
                protocol::v10::WriteTaskReport(
                    m_context.request.requestId, m_context.selection, m_context.outputEncoding,
                    m_context.pluginInstanceId, {TaskDelivered{m_context.outputEncoding, 2, receipt}, "模拟错误摘要"},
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
    void Write(brpc::StreamId stream, task::v10::TaskStreamFrame frame)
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

TEST_F(SubscriptionStreamTest, ReverseSourceRejectsBadResultDigestWithoutCompleteDeliveryAcknowledgement)
{
    const auto context = SubscriptionContract(GenerateUuidV4(), m_instance, 2);
    Completion completion;
    auto result = completion.outcome->get_future();
    SourceService service(*m_source, context, "{}", completion.Callbacks());
    TestListener listener(service);
    brpc::Channel channel;
    Connect(channel, listener.Endpoint());
    CorruptResultConsumer consumer(context);
    auto closed = consumer.closed.get_future();
    brpc::Controller controller;
    brpc::StreamOptions options;
    options.handler = &consumer;
    brpc::StreamId stream = brpc::INVALID_STREAM_ID;
    struct StreamCleanup
    {
        brpc::StreamId& stream;
        std::future<void>& closed;
        ~StreamCleanup()
        {
            if (stream != brpc::INVALID_STREAM_ID) {
                brpc::StreamClose(stream);
                closed.wait();
            }
        }
    } cleanup{stream, closed};
    ASSERT_EQ(brpc::StreamCreate(&stream, controller, &options), 0);
    test_stream::OpenRequest request;
    test_stream::OpenResponse response;
    test_stream::StreamTestService_Stub stub(&channel);
    stub.Open(&controller, &request, &response, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    ASSERT_TRUE(response.accepted());
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_FALSE(result.get().IsSucceeded());
    brpc::StreamClose(stream);
    EXPECT_EQ(closed.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(consumer.acknowledgements.load(), 0);
    EXPECT_EQ(consumer.writeFailures.load(), 0);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(SubscriptionStreamTest, FailedFetchHandshakeReleasesExecuteCaptureAndAllStreamResources)
{
    const auto context = SubscriptionContract(GenerateUuidV4(), m_instance, 2);
    RejectedService service;
    TestListener listener(service);
    auto capture = std::make_shared<int>(0);
    std::weak_ptr<int> released = capture;
    TaskStreamExecutorCallbacks callbacks;
    callbacks.execute = [capture](TaskRequest, TaskDone) { ++*capture; };
    auto session = Fetch(listener.Endpoint(), context, std::move(callbacks));
    capture.reset();
    ASSERT_TRUE(session);
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
    EXPECT_TRUE(released.expired());
    const auto snapshot = m_consumer->Snapshot();
    EXPECT_EQ(snapshot.sessions, 0U);
    EXPECT_EQ(snapshot.receivers, 0U);
    EXPECT_EQ(snapshot.outgoingSize, 0U);
}

TEST_F(SubscriptionStreamTest, ClosedSessionsReleaseBothRoleCapturesAfterAcknowledgementTail)
{
    const auto contract = SubscriptionContract(GenerateUuidV4(), m_instance, 2);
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
    SourceService service(*m_source, contract, "{}", std::move(sourceCallbacks));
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
    auto session = Fetch(listener.Endpoint(), contract, std::move(executorCallbacks));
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

TEST_F(SubscriptionStreamTest, CompleteAcknowledgementAndRealCloseNotifyOnceDespiteCallbackExceptions)
{
    auto context = SubscriptionContract(GenerateUuidV4(), m_instance, 2);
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
    SourceService service(*m_source, context, "{}", completion.Callbacks());
    TestListener listener(service);
    auto session = Fetch(listener.Endpoint(), context, std::move(callbacks));
    ASSERT_TRUE(session);
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(result.get().IsSucceeded());
    ASSERT_EQ(acknowledgement.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(m_consumer->WaitDrained(2s));
    EXPECT_EQ(confirmations->load(), 1);
    EXPECT_EQ(closures->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
}

TEST_F(SubscriptionStreamTest, CompleteAcknowledgementAfterExecutionDeadlinePreservesSentResultMetadata)
{
    auto executor = SubscriptionContract(GenerateUuidV4(), m_instance, 2);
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
        // 模拟结果提交尾部跨过执行端期限；完整接管确认不能改写已经发出的终态。
        std::promise<void> deadline;
        deadline.get_future().wait_until(executionDeadline);
    };
    auto result = completion.outcome->get_future();
    SourceService service(*m_source, source, "{}", std::move(sourceCallbacks));
    TestListener listener(service);
    auto session = Fetch(listener.Endpoint(), executor, std::move(executorCallbacks));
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

class SubscribedRelay final
{
public:
    explicit SubscribedRelay(TaskStreamContract context)
        : context(std::move(context))
        , connected(consumerConnected.get_future())
    {
    }
    TaskStreamContract context;
    TaskRelayCallbacks callbacks;
    TaskRelay relay;
    std::mutex mutex;
    std::shared_ptr<TaskRelay::Session> session;
    std::promise<void> published;
    std::promise<bool> consumerConnected;
    std::future<bool> connected;
    std::promise<TaskReport> delivery;
    std::atomic<int> reports{0};
    TaskReportDone observer;
};

class PublishRelayService final : public test_stream::StreamTestService
{
public:
    explicit PublishRelayService(SubscribedRelay& subscribed)
        : m_subscribed(subscribed)
    {
    }
    void Open(
        google::protobuf::RpcController* raw, const test_stream::OpenRequest*, test_stream::OpenResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        auto callbacks = std::move(m_subscribed.callbacks);
        callbacks.complete = [&subscribed = m_subscribed](TaskReport report) {
            if (++subscribed.reports == 1) {
                subscribed.delivery.set_value(std::move(report));
            }
            throw std::runtime_error("模拟原交付通知异常");
        };
        auto session =
            m_subscribed.relay.Accept(*static_cast<brpc::Controller*>(raw), m_subscribed.context, std::move(callbacks));
        if (session && m_subscribed.observer) {
            EXPECT_TRUE(session->ObserveDelivery(std::move(m_subscribed.observer)));
        }
        {
            std::lock_guard<std::mutex> lock(m_subscribed.mutex);
            m_subscribed.session = session;
        }
        m_subscribed.published.set_value();
        const bool accepted =
            session && m_subscribed.connected.wait_for(3s) == std::future_status::ready && m_subscribed.connected.get();
        response->set_accepted(accepted);
        if (!accepted && session) {
            session->Cancel();
        }
    }

private:
    SubscribedRelay& m_subscribed;
};

class FetchRelayService final : public test_stream::StreamTestService
{
public:
    explicit FetchRelayService(SubscribedRelay& subscribed)
        : m_subscribed(subscribed)
    {
    }
    void Open(
        google::protobuf::RpcController* raw, const test_stream::OpenRequest*, test_stream::OpenResponse* response,
        google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        std::shared_ptr<TaskRelay::Session> session;
        {
            std::lock_guard<std::mutex> lock(m_subscribed.mutex);
            session = m_subscribed.session;
        }
        const bool accepted = session && session->AcceptConsumer(*static_cast<brpc::Controller*>(raw)) &&
                              session->BindContract(m_subscribed.context) && session->ConfirmHandshake();
        response->set_accepted(accepted);
        guard.release()->Run();
        m_subscribed.consumerConnected.set_value(accepted);
    }

private:
    SubscribedRelay& m_subscribed;
};

TEST_F(SubscriptionStreamTest, ReverseRelayForwardsBoundedInputAndReportsOnlyCompleteResultAcknowledgement)
{
    const std::string bytes(2 * payload::kChunkBytes + 31, 'r');
    const auto context = SubscriptionContract(GenerateUuidV4(), m_instance, bytes.size());
    SubscribedRelay subscribed(context);
    auto observers = std::make_shared<std::atomic<int>>(0);
    auto capture = std::make_shared<int>(1);
    std::weak_ptr<int> observerTail = capture;
    subscribed.observer = [observers, capture](TaskReport report) {
        EXPECT_TRUE(report.IsSucceeded());
        ++*observers;
        EXPECT_EQ(*capture, 1);
    };
    capture.reset();
    auto published = subscribed.published.get_future();
    auto report = subscribed.delivery.get_future();
    PublishRelayService publishService(subscribed);
    FetchRelayService fetchService(subscribed);
    TestListener publisher(publishService);
    TestListener fetcher(fetchService);
    Completion completion;
    auto result = completion.outcome->get_future();
    brpc::Channel channel;
    Connect(channel, publisher.Endpoint());
    brpc::Controller controller;
    auto source = m_source->Create(controller, context, payload::Payload(bytes), completion.Callbacks());
    ASSERT_TRUE(source);
    test_stream::OpenRequest request;
    test_stream::OpenResponse response;
    test_stream::StreamTestService_Stub stub(&channel);
    auto publishing = std::async(std::launch::async, [&] { stub.Open(&controller, &request, &response, nullptr); });
    ASSERT_EQ(published.wait_for(3s), std::future_status::ready);
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto consumer = Fetch(fetcher.Endpoint(), context, Echo(context, calls));
    ASSERT_TRUE(consumer);
    publishing.get();
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    ASSERT_TRUE(response.accepted());
    source->StartInput();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    auto outcome = result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    auto received = std::move(std::get<TaskSuccess>(outcome.value).result).TakeBytes(bytes.size());
    ASSERT_TRUE(std::holds_alternative<std::string>(received));
    EXPECT_EQ(std::get<std::string>(received), bytes);
    ASSERT_EQ(report.wait_for(3s), std::future_status::ready);
    EXPECT_TRUE(report.get().IsSucceeded());
    EXPECT_EQ(subscribed.reports.load(), 1);
    EXPECT_EQ(observers->load(), 1);
    EXPECT_EQ(calls->load(), 1);
    EXPECT_EQ(completion.notifications->load(), 1);
    subscribed.relay.Close();
    EXPECT_TRUE(subscribed.relay.WaitDrained(2s));
    EXPECT_TRUE(observerTail.expired());
    EXPECT_FALSE(subscribed.session->ObserveDelivery([](TaskReport) {}));
    const auto snapshot = subscribed.relay.Snapshot();
    EXPECT_EQ(snapshot.receivers, 0U);
    EXPECT_EQ(snapshot.outgoingSize, 0U);
}
TEST_F(SubscriptionStreamTest, RelayNeverRewritesMalformedFailureIntoAConfirmedDelivery)
{
    auto context = SubscriptionContract(GenerateUuidV4(), m_instance, 2);
    auto classified = std::make_shared<std::atomic<int>>(0);
    auto received = std::make_shared<std::atomic<int>>(0);
    SubscribedRelay subscribed(context);
    subscribed.callbacks.classifyFailure = [classified](TaskReport report) {
        if (report.Code() == ExecutionCode::kInstanceMismatch) {
            ++*classified;
        }
        return report;
    };
    subscribed.callbacks.resultReceived = [received](TaskReport) { ++*received; };
    auto published = subscribed.published.get_future();
    PublishRelayService publishService(subscribed);
    FetchRelayService fetchService(subscribed);
    TestListener publisher(publishService);
    TestListener fetcher(fetchService);
    Completion completion;
    auto result = completion.outcome->get_future();
    brpc::Channel sourceChannel;
    Connect(sourceChannel, publisher.Endpoint());
    brpc::Controller sourceController;
    // 调用方可收到中转生成的明确失败；这里只观测中转是否误确认插件原始非法报告。
    auto source = m_source->Create(sourceController, context, payload::Payload("{}"), completion.Callbacks());
    ASSERT_TRUE(source);
    test_stream::OpenRequest publishingRequest;
    test_stream::OpenResponse publishingResponse;
    test_stream::StreamTestService_Stub publisherStub(&sourceChannel);
    auto publishing = std::async(std::launch::async, [&] {
        publisherStub.Open(&sourceController, &publishingRequest, &publishingResponse, nullptr);
    });
    ASSERT_EQ(published.wait_for(3s), std::future_status::ready);
    brpc::Channel consumerChannel;
    Connect(consumerChannel, fetcher.Endpoint());
    CorruptResultConsumer consumer(context, CorruptResultConsumer::ResponseKind::kMalformedFailure);
    auto closed = consumer.closed.get_future();
    brpc::Controller consumerController;
    brpc::StreamOptions options;
    options.handler = &consumer;
    brpc::StreamId stream = brpc::INVALID_STREAM_ID;
    struct Cleanup
    {
        brpc::StreamId& stream;
        std::future<void>& closed;
        ~Cleanup()
        {
            if (stream != brpc::INVALID_STREAM_ID) {
                brpc::StreamClose(stream);
                closed.wait();
            }
        }
    } cleanup{stream, closed};
    ASSERT_EQ(brpc::StreamCreate(&stream, consumerController, &options), 0);
    test_stream::OpenRequest fetchRequest;
    test_stream::OpenResponse fetchResponse;
    test_stream::StreamTestService_Stub fetcherStub(&consumerChannel);
    fetcherStub.Open(&consumerController, &fetchRequest, &fetchResponse, nullptr);
    ASSERT_FALSE(consumerController.Failed()) << consumerController.ErrorText();
    publishing.get();
    ASSERT_FALSE(sourceController.Failed()) << sourceController.ErrorText();
    source->StartInput();
    ASSERT_EQ(result.wait_for(3s), std::future_status::ready);
    EXPECT_FALSE(result.get().IsSucceeded());
    EXPECT_EQ(received->load(), 0);
    EXPECT_EQ(classified->load(), 0);
    EXPECT_EQ(consumer.acknowledgements.load(), 0);
    subscribed.relay.Close();
    EXPECT_TRUE(subscribed.relay.WaitDrained(2s));
}
}  // namespace
}  // namespace dcp

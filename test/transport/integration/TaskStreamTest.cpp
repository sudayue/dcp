#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <brpc/stream.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "task_stream_test.pb.h"
#include "task_stream_v8.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"

namespace dcp {
namespace {
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
using Clock = std::chrono::steady_clock;

TaskStreamContext Context(
    const std::string& id, const std::string& instance, std::size_t bytes, std::chrono::milliseconds remaining = 2s
)
{
    TaskStreamContext result;
    result.requestId = id;
    result.selection = {
        {"test.echo", "1.0.0", std::string(64, 'a')},
        "compute",
        {"test.input", 1, execution_contract::PayloadEncoding::kJson}
    };
    result.outputSchema = {"test.output", 1, execution_contract::PayloadEncoding::kJson};
    result.pluginInstanceId = instance;
    result.inputBytes = bytes;
    result.maxInputBytes = 8 * payload::kChunkBytes;
    result.maxResultBytes = 8 * payload::kChunkBytes;
    result.deadline = Clock::now() + remaining;
    return result;
}

class EchoService final : public test_stream::StreamTestService
{
public:
    EchoService(TaskStream& streams, std::string instance)
        : m_streams(streams)
        , m_instance(std::move(instance))
    {
    }
    void Open(
        google::protobuf::RpcController* raw, const test_stream::OpenRequest* request,
        test_stream::OpenResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        auto context = Context(
            request->request_id(), m_instance, static_cast<std::size_t>(request->input_bytes()),
            std::chrono::milliseconds(request->timeout_ms())
        );
        if (denyInput) {
            context.admitInput = [](std::size_t) -> std::optional<execution_contract::ExecutionFailure> {
                return execution_contract::ExecutionFailure{
                    ExecutionCode::kUnavailable, "模拟接纳容量不足", std::nullopt, ExecutionFact::kNotStarted
                };
            };
        }
        auto receipt =
            execution_contract::ExecutionReceipt{context.selection.release, context.selection.operation, m_instance};
        auto session = m_streams.Accept(
            *static_cast<brpc::Controller*>(raw), std::move(context),
            [this, receipt](TaskRequest input, TaskDone done) {
                ++calls;
                inputWasMemory.store(input.input.IsMemory());
                if (deferResult) {
                    std::lock_guard<std::mutex> lock(m_mutex);
                    m_input.emplace(std::move(input));
                    m_done = std::move(done);
                    m_entered.set_value();
                    return;
                }
                auto bytes = std::move(input.input).TakeBytes(8 * payload::kChunkBytes);
                if (const auto* failure = std::get_if<payload::FileFailure>(&bytes)) {
                    done(TaskOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message));
                    return;
                }
                auto actualReceipt = receipt;
                if (wrongInstance) {
                    actualReceipt.pluginInstanceId = GenerateUuidV4();
                }
                auto makeResult = [&] {
                    return TaskOutcome::Succeeded(
                        payload::Payload(
                            {"test.output", 1, execution_contract::PayloadEncoding::kJson}, std::get<std::string>(bytes)
                        ),
                        "完成", actualReceipt
                    );
                };
                done(makeResult());
                if (duplicateResult) {
                    done(makeResult());
                }
            }
        );
        response->set_accepted(session != nullptr);
    }
    std::future<void> Entered() { return m_entered.get_future(); }
    void ReleaseResult()
    {
        TaskDone done;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            done = std::move(m_done);
            m_input.reset();
        }
        if (done) {
            done(TaskOutcome::Succeeded(
                payload::Payload({"test.output", 1, execution_contract::PayloadEncoding::kJson}, "late"), "",
                {{"test.echo", "1.0.0", std::string(64, 'a')}, "compute", m_instance}
            ));
        }
    }
    std::atomic<int> calls{0};
    std::atomic<bool> inputWasMemory{true};
    bool deferResult = false;
    bool duplicateResult = false;
    bool wrongInstance = false;
    bool denyInput = false;

private:
    TaskStream& m_streams;
    std::string m_instance;
    std::mutex m_mutex;
    std::promise<void> m_entered;
    std::optional<TaskRequest> m_input;
    TaskDone m_done;
};

class RelayService final : public test_stream::StreamTestService
{
public:
    RelayService(const std::string& endpoint, std::string instance)
        : m_instance(std::move(instance))
    {
        brpc::ChannelOptions options;
        options.protocol = "baidu_std";
        options.max_retry = 0;
        options.backup_request_ms = -1;
        options.timeout_ms = 2000;
        if (m_channel.Init(endpoint.c_str(), &options) != 0) {
            throw std::runtime_error("测试中转通道失败");
        }
    }
    void Open(
        google::protobuf::RpcController* raw, const test_stream::OpenRequest* request,
        test_stream::OpenResponse* response, google::protobuf::Closure* done
    ) override
    {
        brpc::ClosureGuard guard(done);
        auto context = Context(
            request->request_id(), m_instance, static_cast<std::size_t>(request->input_bytes()),
            std::chrono::milliseconds(request->timeout_ms())
        );
        auto session = relay.Accept(*static_cast<brpc::Controller*>(raw), context, [this](TaskReport report) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_reports.push_back(std::move(report));
        });
        if (!session) {
            return;
        }
        brpc::Controller controller;
        if (!session->Bind(controller)) {
            session->Cancel();
            return;
        }
        controller.set_timeout_ms(static_cast<int>(request->timeout_ms()));
        auto nextRequest = *request;
        nextRequest.set_timeout_ms(static_cast<std::uint64_t>(std::max<std::int64_t>(
            1, std::chrono::duration_cast<std::chrono::milliseconds>(context.deadline - Clock::now()).count()
        )));
        test_stream::OpenResponse downstream;
        test_stream::StreamTestService_Stub stub(&m_channel);
        stub.Open(&controller, &nextRequest, &downstream, nullptr);
        if (controller.Failed() || !downstream.accepted()) {
            session->Reject(
                {execution_contract::ExecutionFailure{
                     ExecutionCode::kUnavailable, {}, std::nullopt, ExecutionFact::kNotStarted
                 },
                 "下游握手失败"}
            );
            return;
        }
        if (!session->ConfirmHandshake()) {
            session->Cancel();
            return;
        }
        response->set_accepted(true);
    }
    std::vector<TaskReport> Reports()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reports;
    }
    TaskRelay relay;

private:
    std::string m_instance;
    brpc::Channel m_channel;
    std::mutex m_mutex;
    std::vector<TaskReport> m_reports;
};

class RelayHop final
{
public:
    RelayHop(const std::string& downstream, const std::string& instance)
        : service(downstream, instance)
    {
        if (m_server.AddService(&service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            m_server.Start("127.0.0.1:0", nullptr) != 0) {
            throw std::runtime_error("测试中转监听失败");
        }
    }
    ~RelayHop()
    {
        service.relay.Close();
        EXPECT_TRUE(service.relay.WaitDrained(2s));
        m_server.Stop(0);
        m_server.Join();
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    RelayService service;

private:
    brpc::Server m_server;
};

class TaskStreamTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-stream-" + GenerateUuidV4());
        auto files = [&](const char* name) {
            payload::FileStoreOptions options;
            options.directory = m_directory / name;
            options.minFreeBytes = 0;
            options.maxTotalBytes = 32 * payload::kChunkBytes;
            options.maxResultBytes = 8 * payload::kChunkBytes;
            return std::make_shared<payload::FileStore>(options);
        };
        m_clientFiles = files("client");
        m_serverFiles = files("server");
        m_client = std::make_unique<TaskStream>(TaskStreamOptions{m_clientFiles});
        m_serverStreams = std::make_unique<TaskStream>(TaskStreamOptions{m_serverFiles});
        m_instance = GenerateUuidV4();
        m_service = std::make_unique<EchoService>(*m_serverStreams, m_instance);
        ASSERT_EQ(m_server.AddService(m_service.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        brpc::ChannelOptions options;
        options.protocol = "baidu_std";
        options.max_retry = 0;
        options.backup_request_ms = -1;
        options.timeout_ms = 2000;
        ASSERT_EQ(m_channel.Init(("127.0.0.1:" + std::to_string(m_server.listen_address().port)).c_str(), &options), 0);
    }
    void TearDown() override
    {
        m_client->Close();
        m_serverStreams->Close();
        m_service->ReleaseResult();
        EXPECT_TRUE(m_client->WaitDrained(2s));
        EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
        m_server.Stop(0);
        m_server.Join();
        m_service.reset();
        m_client.reset();
        m_serverStreams.reset();
        m_clientFiles.reset();
        m_serverFiles.reset();
        std::filesystem::remove_all(m_directory);
    }
    struct Call
    {
        std::shared_ptr<TaskStream::Session> session;
        std::future<TaskOutcome> result;
        std::shared_ptr<std::atomic<int>> notifications;
    };
    class RawHandler final : public brpc::StreamInputHandler
    {
    public:
        int on_received_messages(brpc::StreamId, butil::IOBuf* const[], std::size_t) override { return 0; }
        void on_idle_timeout(brpc::StreamId) override {}
        void on_closed(brpc::StreamId) override { closed.set_value(); }
        std::promise<void> closed;
    };
    struct RawCall
    {
        std::shared_ptr<RawHandler> handler;
        std::future<void> closed;
        brpc::StreamId id = brpc::INVALID_STREAM_ID;
        std::string requestId;
        RawCall() = default;
        RawCall(RawCall&& other) noexcept
            : handler(std::move(other.handler))
            , closed(std::move(other.closed))
            , id(std::exchange(other.id, brpc::INVALID_STREAM_ID))
            , requestId(std::move(other.requestId))
        {
        }
        RawCall(const RawCall&) = delete;
        ~RawCall()
        {
            if (id != brpc::INVALID_STREAM_ID) {
                brpc::StreamClose(id);
                closed.wait();
            }
        }
    };
    RawCall OpenRaw(std::size_t bytes)
    {
        RawCall call;
        call.handler = std::make_shared<RawHandler>();
        call.closed = call.handler->closed.get_future();
        call.requestId = GenerateUuidV4();
        brpc::Controller controller;
        brpc::StreamOptions options;
        options.handler = call.handler.get();
        EXPECT_EQ(brpc::StreamCreate(&call.id, controller, &options), 0);
        test_stream::OpenRequest request;
        request.set_request_id(call.requestId);
        request.set_input_bytes(bytes);
        request.set_timeout_ms(2000);
        test_stream::OpenResponse response;
        test_stream::StreamTestService_Stub stub(&m_channel);
        stub.Open(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        EXPECT_TRUE(response.accepted());
        return call;
    }
    void RawControl(RawCall& call, task_stream::v8::TaskStreamFrame frame)
    {
        frame.set_protocol_version(8);
        frame.set_request_id(call.requestId);
        butil::IOBuf packet;
        const unsigned char tag = 1;
        packet.append(&tag, 1);
        packet.append(frame.SerializeAsString());
        EXPECT_EQ(brpc::StreamWrite(call.id, packet), 0);
    }
    void RawHeader(RawCall& call, std::size_t bytes, std::string digest)
    {
        auto context = Context(call.requestId, m_instance, bytes);
        task_stream::v8::TaskStreamFrame frame;
        protocol::v8::WritePayloadSchema(context.selection.input, frame.mutable_input()->mutable_schema());
        frame.mutable_input()->set_length(bytes);
        frame.mutable_input()->set_sha256(std::move(digest));
        RawControl(call, std::move(frame));
    }
    void RawData(RawCall& call, std::string_view bytes)
    {
        butil::IOBuf packet;
        const unsigned char tag = 0;
        packet.append(&tag, 1);
        packet.append(bytes.data(), bytes.size());
        EXPECT_EQ(brpc::StreamWrite(call.id, packet), 0);
    }
    Call Open(
        std::string bytes, std::chrono::milliseconds remaining = 2s, TaskPayloadReceiverFactory receiveResult = {}
    )
    {
        const auto id = GenerateUuidV4();
        auto promise = std::make_shared<std::promise<TaskOutcome>>();
        Call call;
        call.result = promise->get_future();
        call.notifications = std::make_shared<std::atomic<int>>(0);
        auto context = Context(id, m_instance, bytes.size(), remaining);
        context.receiveResult = std::move(receiveResult);
        brpc::Controller controller;
        controller.set_timeout_ms(static_cast<int>(remaining.count()));
        call.session = m_client->Create(
            controller, context, payload::Payload(context.selection.input, std::move(bytes)),
            [promise, notifications = call.notifications](TaskOutcome outcome) {
                if (notifications->fetch_add(1) == 0) {
                    promise->set_value(std::move(outcome));
                }
            }
        );
        EXPECT_TRUE(call.session);
        if (!call.session) {
            return call;
        }
        test_stream::OpenRequest request;
        request.set_request_id(id);
        request.set_input_bytes(*context.inputBytes);
        request.set_timeout_ms(static_cast<std::uint64_t>(remaining.count()));
        test_stream::OpenResponse response;
        test_stream::StreamTestService_Stub stub(&m_channel);
        stub.Open(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        EXPECT_TRUE(response.accepted());
        if (controller.Failed() || !response.accepted()) {
            call.session->FailHandshake(controller.ErrorText());
        }
        return call;
    }
    std::string Bytes(TaskOutcome outcome)
    {
        EXPECT_TRUE(outcome.IsSucceeded()) << outcome.message;
        auto& result = std::get<TaskSuccess>(outcome.value).result;
        return std::get<std::string>(std::move(result).TakeBytes(8 * payload::kChunkBytes));
    }
    std::filesystem::path m_directory;
    std::shared_ptr<payload::FileStore> m_clientFiles;
    std::shared_ptr<payload::FileStore> m_serverFiles;
    std::unique_ptr<TaskStream> m_client;
    std::unique_ptr<TaskStream> m_serverStreams;
    std::unique_ptr<EchoService> m_service;
    std::string m_instance;
    brpc::Server m_server;
    brpc::Channel m_channel;
};

TEST_F(TaskStreamTest, HandshakeDoesNotCompleteOrExecuteAndStartingTwiceDoesNotRepeat)
{
    auto call = Open("abc");
    EXPECT_EQ(call.result.wait_for(20ms), std::future_status::timeout);
    EXPECT_EQ(m_service->calls.load(), 0);
    call.session->StartInput();
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(Bytes(call.result.get()), "abc");
    EXPECT_EQ(m_service->calls.load(), 1);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
}

TEST_F(TaskStreamTest, LargeInputAndResultUseOwnedFilesAcrossChunks)
{
    const std::string bytes(3 * payload::kChunkBytes + 17, 'x');
    auto call = Open(bytes);
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    auto result = call.result.get();
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_FALSE(m_service->inputWasMemory.load());
    EXPECT_FALSE(std::get<TaskSuccess>(result.value).result.IsMemory());
    EXPECT_EQ(Bytes(std::move(result)), bytes);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_serverFiles->UsedBytes(), 0U);
    EXPECT_EQ(m_client->Snapshot().outgoingBytes, 0U);
    EXPECT_EQ(m_client->Snapshot().receivers, 0U);
}

TEST_F(TaskStreamTest, EmptyAndThresholdInputsHaveDistinctValidStates)
{
    const std::array<std::size_t, 3> sizes{0, payload::kInlineBytes, payload::kInlineBytes + 1};
    for (const auto size : sizes) {
        auto call = Open(std::string(size, 'x'));
        call.session->StartInput();
        ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
        EXPECT_EQ(Bytes(call.result.get()), std::string(size, 'x'));
        EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
        EXPECT_TRUE(m_client->WaitDrained(2s));
    }
}

TEST_F(TaskStreamTest, DuplicateResultDoesNotDeliverTwice)
{
    m_service->duplicateResult = true;
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(Bytes(call.result.get()), "abc");
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
}

TEST_F(TaskStreamTest, WrongInstanceReceiptNeverDeliversSuccess)
{
    m_service->wrongInstance = true;
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(call.result.get().IsSucceeded());
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(m_clientFiles->UsedBytes(), 0U);
}

TEST_F(TaskStreamTest, RejectedInputDoesNotExecute)
{
    m_service->denyInput = true;
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(call.result.get().Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(m_service->calls.load(), 0);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_serverFiles->UsedBytes(), 0U);
}

TEST_F(TaskStreamTest, CancelKeepsLateCallbackSafeAndDoesNotRepeatCompletion)
{
    m_service->deferResult = true;
    auto entered = m_service->Entered();
    auto call = Open(std::string(payload::kInlineBytes + 1, 'x'));
    call.session->StartInput();
    ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
    call.session->Cancel();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(call.result.get().Code(), ExecutionCode::kCancelled);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    m_service->ReleaseResult();
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
    EXPECT_EQ(m_serverFiles->UsedBytes(), 0U);
}

TEST_F(TaskStreamTest, LocalResultCapacityRejectsAsUnavailableAndPreservesSingleDelivery)
{
    auto call = Open(
        "abc", 2s,
        [](PayloadSchema, std::size_t,
           std::string_view) -> std::variant<payload::PayloadReceiver, payload::FileFailure> {
            return payload::FileFailure{payload::FileCode::kCapacity, "调用方结果缓存容量不足"};
        }
    );
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    const auto result = call.result.get();
    EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
    EXPECT_EQ(result.message, "调用方结果缓存容量不足");
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
    EXPECT_EQ(m_clientFiles->UsedBytes(), 0U);
}

TEST_F(TaskStreamTest, ResultFactoryMayCancelImmediatelyWithoutSessionLockDeadlock)
{
    auto call = Open("abc", 2s, [this](PayloadSchema schema, std::size_t bytes, std::string_view digest) {
        m_client->Close();
        return payload::PayloadReceiver::Begin(std::move(schema), bytes, bytes, *m_clientFiles, digest);
    });
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(call.result.get().IsSucceeded());
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
}

TEST_F(TaskStreamTest, WaitDrainedIncludesCompletionCallbackTail)
{
    std::promise<void> release;
    auto released = release.get_future().share();
    std::promise<void> entered;
    const auto id = GenerateUuidV4();
    auto context = Context(id, m_instance, 0);
    brpc::Controller controller;
    auto session =
        m_client->Create(controller, context, payload::Payload(context.selection.input, {}), [&](TaskOutcome) {
            entered.set_value();
            released.wait();
        });
    ASSERT_TRUE(session);
    // 尚未握手，失败路径也必须计入完成责任的使用尾部。
    auto cancellation = std::async(std::launch::async, [&] { session->Cancel(); });
    ASSERT_EQ(entered.get_future().wait_for(2s), std::future_status::ready);
    m_client->Close();
    EXPECT_FALSE(m_client->WaitDrained(20ms));
    release.set_value();
    cancellation.get();
    EXPECT_TRUE(m_client->WaitDrained(2s));
}

TEST_F(TaskStreamTest, DeadlineDoesNotWaitForAlgorithmOrRepeatedIdleNotifications)
{
    m_service->deferResult = true;
    auto entered = m_service->Entered();
    const auto begin = Clock::now();
    auto call = Open("abc", 120ms);
    call.session->StartInput();
    ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(call.result.wait_for(20ms), std::future_status::timeout);
    ASSERT_EQ(call.result.wait_for(400ms), std::future_status::ready);
    EXPECT_EQ(call.result.get().Code(), ExecutionCode::kTimeout);
    EXPECT_LT(Clock::now() - begin, 500ms);
    m_service->ReleaseResult();
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
}

TEST_F(TaskStreamTest, SessionCapacityRejectsBeforeSendingInput)
{
    m_client = std::make_unique<TaskStream>(TaskStreamOptions{m_clientFiles, 1});
    auto first = Open("abc");
    brpc::Controller controller;
    auto promise = std::make_shared<std::promise<TaskOutcome>>();
    auto future = promise->get_future();
    auto context = Context(GenerateUuidV4(), m_instance, 3);
    auto second = m_client->Create(
        controller, context, payload::Payload(context.selection.input, "abc"),
        [promise](TaskOutcome result) { promise->set_value(std::move(result)); }
    );
    EXPECT_FALSE(second);
    ASSERT_EQ(future.wait_for(1s), std::future_status::ready);
    EXPECT_FALSE(future.get().IsSucceeded());
    EXPECT_EQ(m_service->calls.load(), 0);
    first.session->Cancel();
    EXPECT_TRUE(m_client->WaitDrained(2s));
}

TEST_F(TaskStreamTest, OutgoingByteCapacityIncludesWholeSourceAndReturnsAfterFailure)
{
    m_client = std::make_unique<TaskStream>(TaskStreamOptions{m_clientFiles, 256, 4, 2});
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(1s), std::future_status::ready);
    EXPECT_FALSE(call.result.get().IsSucceeded());
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(m_client->Snapshot().outgoingBytes, 0U);
    EXPECT_EQ(m_service->calls.load(), 0);
}

TEST_F(TaskStreamTest, TwoRelayHopsForwardLargeBodiesWithoutIntermediateFiles)
{
    const auto finalEndpoint = "127.0.0.1:" + std::to_string(m_server.listen_address().port);
    RelayHop first(finalEndpoint, m_instance);
    RelayHop second(first.Endpoint(), m_instance);
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.max_retry = 0;
    ASSERT_EQ(m_channel.Init(second.Endpoint().c_str(), &options), 0);
    const std::string bytes(3 * payload::kChunkBytes + 23, 'r');
    auto call = Open(bytes);
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(Bytes(call.result.get()), bytes);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_TRUE(first.service.relay.WaitDrained(2s));
    EXPECT_TRUE(second.service.relay.WaitDrained(2s));
    for (auto* hop : {&first, &second}) {
        const auto reports = hop->service.Reports();
        ASSERT_EQ(reports.size(), 1U);
        ASSERT_TRUE(reports.front().IsSucceeded()) << reports.front().message;
        EXPECT_EQ(std::get<TaskDelivered>(reports.front().value).bytes, bytes.size());
        EXPECT_EQ(hop->service.relay.Snapshot().sessions, 0U);
        EXPECT_EQ(hop->service.relay.Snapshot().senders, 0U);
    }
    EXPECT_EQ(
        std::distance(std::filesystem::directory_iterator(m_directory), std::filesystem::directory_iterator{}), 2
    );
    EXPECT_EQ(m_service->calls.load(), 1);
}

TEST_F(TaskStreamTest, RelayCancellationClosesBothDirectionsAndKeepsLateBusinessCallbackSafe)
{
    m_service->deferResult = true;
    auto entered = m_service->Entered();
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.max_retry = 0;
    ASSERT_EQ(m_channel.Init(hop.Endpoint().c_str(), &options), 0);
    auto call = Open(std::string(payload::kInlineBytes + 1, 'c'));
    call.session->StartInput();
    ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
    call.session->Cancel();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(call.result.get().IsSucceeded());
    EXPECT_TRUE(hop.service.relay.WaitDrained(2s));
    const auto reports = hop.service.Reports();
    ASSERT_EQ(reports.size(), 1U);
    EXPECT_FALSE(reports.front().IsSucceeded());
    m_service->ReleaseResult();
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
}

TEST_F(TaskStreamTest, IncorrectChecksumNeverExecutesOrPublishesPartialInput)
{
    auto call = OpenRaw(3);
    RawHeader(call, 3, std::string(64, '0'));
    RawData(call, "abc");
    task_stream::v8::TaskStreamFrame end;
    end.set_input_finished(true);
    RawControl(call, std::move(end));
    ASSERT_EQ(call.closed.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_service->calls.load(), 0);
    EXPECT_EQ(m_serverFiles->UsedBytes(), 0U);
}

TEST_F(TaskStreamTest, DuplicateInputHeaderDoesNotCreateAnotherReceiver)
{
    const auto bytes = payload::kInlineBytes + 1;
    auto call = OpenRaw(bytes);
    RawHeader(call, bytes, std::string(64, '0'));
    RawHeader(call, bytes, std::string(64, '0'));
    ASSERT_EQ(call.closed.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_service->calls.load(), 0);
    EXPECT_EQ(m_serverFiles->UsedBytes(), 0U);
    EXPECT_EQ(m_serverStreams->Snapshot().receivers, 0U);
}

TEST_F(TaskStreamTest, OversizedBlockRollsBackReservedInput)
{
    auto call = OpenRaw(payload::kChunkBytes + 1);
    RawHeader(call, payload::kChunkBytes + 1, std::string(64, '0'));
    RawData(call, std::string(payload::kChunkBytes + 1, 'x'));
    ASSERT_EQ(call.closed.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_service->calls.load(), 0);
    EXPECT_EQ(m_serverFiles->UsedBytes(), 0U);
}
}  // namespace
}  // namespace dcp

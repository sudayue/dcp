#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <brpc/stream.h>
#include <butil/iobuf.h>
#include <gflags/gflags.h>
#include <gtest/gtest.h>

#include "infra/identity/Uuid.h"
#include "support/ScopeExit.h"
#include "support/TaskStreamTestPeer.h"
#include "task_execution.pb.h"
#include "task_stream_test.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskStream.h"

namespace brpc {
DECLARE_uint64(max_body_size);
}  // namespace brpc

namespace dcp {
namespace {
constexpr std::size_t kSampleBytes = 64 * 1024;
using namespace std::chrono_literals;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionFact;
using Clock = std::chrono::steady_clock;

TaskStreamContract Contract(
    const std::string& id, const std::string& instance, std::size_t bytes, std::chrono::milliseconds remaining = 2s
)
{
    TaskStreamContract result;
    result.request.requestId = id;
    result.selection = {{"test.echo", "1.0.0"}, "compute"};

    result.inputEncoding = PayloadEncoding::kJson;
    result.outputEncoding = PayloadEncoding::kJson;
    result.pluginInstanceId = instance;
    result.request.inputSize = bytes;
    result.request.maxInputSize = 8 * payload::kChunkBytes;
    result.request.maxResultSize = 8 * payload::kChunkBytes;
    result.request.deadline = Clock::now() + remaining;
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
        std::string error;
        const auto size =
            TaskStream::ReadInputSize(*static_cast<brpc::Controller*>(raw), 8 * payload::kChunkBytes, error);
        if (!size) {
            raw->SetFailed(error);
            return;
        }
        auto contract =
            Contract(request->request_id(), m_instance, *size, std::chrono::milliseconds(request->timeout()));

        contract.request.maxResultSize = resultLimit;
        contract.inputEncoding = encoding;
        contract.outputEncoding = encoding;
        TaskStreamExecutorCallbacks callbacks;
        if (denyInput) {
            callbacks.admitInput = [](std::size_t) -> std::optional<execution_contract::ExecutionFailure> {
                return execution_contract::ExecutionFailure{
                    ExecutionCode::kUnavailable, "模拟接纳容量不足", std::nullopt, ExecutionFact::kNotStarted
                };
            };
        }
        auto receipt =
            execution_contract::ExecutionReceipt{contract.selection.release, contract.selection.operation, m_instance};
        callbacks.execute = [this, receipt](TaskRequest input, TaskDone done) {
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
            if (const auto* failure = std::get_if<storage::FileFailure>(&bytes)) {
                done(TaskOutcome::Failed(ExecutionCode::kExecutionFailed, failure->message));
                return;
            }
            if (inspectInput) {
                inspectInput(std::get<std::string>(bytes));
            }
            if (resultFailure) {
                done({*resultFailure, resultMessage});
                return;
            }
            auto actualReceipt = receipt;
            if (wrongInstance) {
                actualReceipt.pluginInstanceId = GenerateUuidV4();
            }
            auto makeResult = [&] {
                return TaskOutcome::Succeeded(
                    wrongEncoding ? PayloadEncoding::kBinary : encoding, payload::Payload(std::get<std::string>(bytes)),
                    resultMessage, actualReceipt
                );
            };
            done(makeResult());
            if (duplicateResult) {
                done(makeResult());
            }
        };
        const auto deadline = contract.request.deadline;
        auto session =
            m_streams.Accept(*static_cast<brpc::Controller*>(raw), std::move(contract), std::move(callbacks));
        if (!session) {
            m_streams.AcceptRejected(*static_cast<brpc::Controller*>(raw), deadline);
        }
        response->set_accepted(session != nullptr);
    }
    std::future<void> Entered() { return m_entered.get_future(); }
    std::size_t RetainedInputBytes()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_input ? m_input->input.ByteSize() : 0;
    }
    void ReleaseResult(payload::Payload result = payload::Payload("late"))
    {
        TaskDone done;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            done = std::move(m_done);
            m_input.reset();
        }
        if (done) {
            done(
                TaskOutcome::Succeeded(encoding, std::move(result), "", {{"test.echo", "1.0.0"}, "compute", m_instance})
            );
        }
    }
    std::atomic<int> calls{0};
    std::atomic<bool> inputWasMemory{true};
    bool deferResult = false;
    bool duplicateResult = false;
    bool wrongInstance = false;
    bool wrongEncoding = false;
    bool denyInput = false;
    std::function<void(const std::string&)> inspectInput;
    std::optional<execution_contract::ExecutionFailure> resultFailure;
    std::string resultMessage = "完成";
    PayloadEncoding encoding = PayloadEncoding::kJson;
    std::size_t resultLimit = 8 * payload::kChunkBytes;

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
        std::string error;
        const auto size =
            TaskStream::ReadInputSize(*static_cast<brpc::Controller*>(raw), 8 * payload::kChunkBytes, error);
        if (!size) {
            raw->SetFailed(error);
            return;
        }
        auto contract =
            Contract(request->request_id(), m_instance, *size, std::chrono::milliseconds(request->timeout()));
        TaskRelayCallbacks callbacks;
        callbacks.complete = [this](TaskReport report) {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_reports.push_back(std::move(report));
        };
        std::shared_ptr<TaskRelay::Session> session;
        if (awaitSelection) {
            TaskStreamChildRequest child;
            child.request = contract.request;
            child.request.maxResultSize = 0;
            child.operation = {contract.selection.release.pluginId, contract.selection.operation};
            session = relay.AcceptChild(*static_cast<brpc::Controller*>(raw), std::move(child), std::move(callbacks));
        } else {
            session = relay.Accept(*static_cast<brpc::Controller*>(raw), contract, std::move(callbacks));
        }
        if (!session) {
            return;
        }
        brpc::Controller controller;
        if (!session->Bind(controller)) {
            session->Cancel();
            return;
        }
        controller.set_timeout_ms(static_cast<int>(request->timeout()));
        auto nextRequest = *request;
        nextRequest.set_timeout(static_cast<std::uint64_t>(std::max<std::int64_t>(
            1, std::chrono::duration_cast<std::chrono::milliseconds>(contract.request.deadline - Clock::now()).count()
        )));
        test_stream::OpenResponse downstream;
        test_stream::StreamTestService_Stub stub(&m_channel);
        stub.Open(&controller, &nextRequest, &downstream, nullptr);
        if (controller.Failed() || !downstream.accepted()) {
            session->RejectHandshake(
                {execution_contract::ExecutionFailure{
                     ExecutionCode::kUnavailable, {}, std::nullopt, ExecutionFact::kNotStarted
                 },
                 "下游握手失败"}
            );
            return;
        }
        if (beforeBinding) {
            beforeBinding(*session, contract);
        }
        if (awaitSelection && !session->BindContract(contract)) {
            session->Cancel();
            return;
        }
        if (!session->ConfirmHandshake()) {
            session->Cancel();
            return;
        }
        if (afterHandshake) {
            afterHandshake(*session, contract);
        }
        response->set_accepted(true);
    }
    std::vector<TaskReport> Reports()
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_reports;
    }
    TaskRelay relay;
    bool awaitSelection = false;
    std::function<void(TaskRelay::Session&, TaskStreamContract&)> beforeBinding;
    std::function<void(TaskRelay::Session&, const TaskStreamContract&)> afterHandshake;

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
        test::RequireTestDrain(service.relay.WaitDrained(2s), "多跳中转测试流");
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
            storage::FileStoreOptions options;
            options.directory = m_directory / name;
            options.minFreeSize = 0;
            options.maxTotalSize = 32 * payload::kChunkBytes;
            options.maxFileSize = 8 * payload::kChunkBytes;
            return std::make_shared<storage::FileStore>(options);
        };
        m_clientFiles = files("client");
        m_serverFiles = files("server");
        // 每端保留 1 MiB 普通正文额度；其余供文件发送缓冲等关键传输使用。

        auto makeOptions = [](const auto& store) {
            TaskStreamOptions options{store};

            return options;
        };
        m_client = std::make_unique<TaskStream>(makeOptions(m_clientFiles));
        m_serverStreams = std::make_unique<TaskStream>(makeOptions(m_serverFiles));
        m_instance = GenerateUuidV4();
        m_service = std::make_unique<EchoService>(*m_serverStreams, m_instance);
        ASSERT_EQ(m_server.AddService(m_service.get(), brpc::SERVER_DOESNT_OWN_SERVICE), 0);
        ASSERT_EQ(m_server.Start("127.0.0.1:0", nullptr), 0);
        brpc::ChannelOptions options;
        options.protocol = "baidu_std";
        options.max_retry = 0;
        options.backup_request_ms = -1;
        options.timeout_ms = 2000;
        ASSERT_EQ(
            m_channel->Init(("127.0.0.1:" + std::to_string(m_server.listen_address().port)).c_str(), &options), 0
        );
    }
    void TearDown() override
    {
        if (m_client) {
            m_client->Close();
        }
        if (m_serverStreams) {
            m_serverStreams->Close();
        }
        if (m_service) {
            m_service->ReleaseResult();
        }
        if (m_client) {
            test::RequireTestDrain(m_client->WaitDrained(2s), "任务流客户端");
        }
        if (m_serverStreams) {
            test::RequireTestDrain(m_serverStreams->WaitDrained(2s), "任务流服务端");
        }
        m_server.Stop(0);
        m_server.Join();
        m_service.reset();
        m_client.reset();
        m_serverStreams.reset();
        m_clientFiles.reset();
        m_serverFiles.reset();
        if (!m_directory.empty()) {
            std::error_code error;
            std::filesystem::remove_all(m_directory, error);
            EXPECT_FALSE(error) << error.message();
        }
    }
    struct Call
    {
        std::shared_ptr<TaskStream::Session> session;
        std::future<TaskOutcome> result;
        std::shared_ptr<std::atomic<int>> notifications;
        TaskStreamContract contract;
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
    RawCall OpenRaw(std::size_t bytes, std::chrono::milliseconds remaining = 2s, bool expectedAccepted = true)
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
        dcp::task::TaskStreamFrame header;
        header.mutable_input()->set_length(bytes);
        controller.request_attachment().append(header.SerializeAsString());
        request.set_timeout(static_cast<std::uint64_t>(remaining.count()));
        test_stream::OpenResponse response;
        test_stream::StreamTestService_Stub stub(m_channel.get());
        stub.Open(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        EXPECT_EQ(response.accepted(), expectedAccepted);
        return call;
    }
    void RawControl(RawCall& call, const dcp::task::TaskStreamFrame& frame)
    {
        butil::IOBuf packet;
        const unsigned char tag = 1;
        packet.append(&tag, 1);
        packet.append(frame.SerializeAsString());
        EXPECT_EQ(brpc::StreamWrite(call.id, packet), 0);
    }
    void RawHeader(RawCall& call, std::size_t bytes)
    {
        dcp::task::TaskStreamFrame frame;
        frame.mutable_input()->set_length(bytes);
        RawControl(call, frame);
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
        auto contract = Contract(id, m_instance, bytes.size(), remaining);

        contract.request.maxResultSize = m_service->resultLimit;
        contract.inputEncoding = m_service->encoding;
        contract.outputEncoding = m_service->encoding;
        TaskStreamSourceCallbacks callbacks;
        callbacks.receiveResult = std::move(receiveResult);
        brpc::Controller controller;
        controller.set_timeout_ms(static_cast<int>(remaining.count()));
        callbacks.complete = [promise, notifications = call.notifications](TaskOutcome outcome) {
            if (notifications->fetch_add(1) == 0) {
                promise->set_value(std::move(outcome));
            }
        };
        call.contract = contract;
        call.session = test::TaskStreamTestPeer::CreateSource(
            *m_client, controller, contract, payload::Payload(std::move(bytes)), std::move(callbacks)
        );
        EXPECT_TRUE(call.session);
        if (!call.session) {
            return call;
        }
        test_stream::OpenRequest request;
        request.set_request_id(id);
        request.set_timeout(static_cast<std::uint64_t>(remaining.count()));
        test_stream::OpenResponse response;
        test_stream::StreamTestService_Stub stub(m_channel.get());
        stub.Open(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        EXPECT_EQ(response.accepted(), !m_service->denyInput);
        if (controller.Failed()) {
            call.session->FailHandshake(controller.ErrorText());
        } else if (!response.accepted()) {
            call.session->RejectHandshake(
                TaskOutcome::Failed(ExecutionCode::kUnavailable, "测试接纳拒绝", ExecutionFact::kNotStarted)
            );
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
    std::shared_ptr<storage::FileStore> m_clientFiles;
    std::shared_ptr<storage::FileStore> m_serverFiles;

    std::unique_ptr<TaskStream> m_client;
    std::unique_ptr<TaskStream> m_serverStreams;
    std::unique_ptr<EchoService> m_service;
    std::string m_instance;
    brpc::Server m_server;
    // 更换测试端点时创建独立通道，不对已初始化的 Channel 再次 Init。
    std::unique_ptr<brpc::Channel> m_channel = std::make_unique<brpc::Channel>();
};

TEST(TaskStreamInputHeaderTest, MissingMalformedAndOversizedHeaderAreDistinctFromExplicitEmptyInput)
{
    brpc::Controller controller;
    std::string error;
    EXPECT_FALSE(TaskStream::ReadInputSize(controller, 16, error));
    dcp::task::TaskStreamFrame header;
    header.mutable_input()->set_length(0);
    controller.request_attachment().append(header.SerializeAsString());
    EXPECT_EQ(TaskStream::ReadInputSize(controller, 16, error), 0U);
    EXPECT_TRUE(error.empty());
    header.mutable_input()->set_length(17);
    controller.request_attachment().clear();
    controller.request_attachment().append(header.SerializeAsString());
    EXPECT_FALSE(TaskStream::ReadInputSize(controller, 16, error));
    controller.request_attachment().clear();
    controller.request_attachment().append("非法编码");
    EXPECT_FALSE(TaskStream::ReadInputSize(controller, 16, error));
    header.Clear();
    header.mutable_result()->set_length(0);
    controller.request_attachment().clear();
    controller.request_attachment().append(header.SerializeAsString());
    EXPECT_FALSE(TaskStream::ReadInputSize(controller, 16, error));
}

TEST(TaskStreamInputHeaderTest, FragmentedHeaderPreservesAttachmentAndRejectsTruncatedOrTrailingBytes)
{
    dcp::task::TaskStreamFrame header;
    header.mutable_input()->set_length(65536);
    const auto bytes = header.SerializeAsString();
    brpc::Controller controller;
    auto& attachment = controller.request_attachment();
    for (const char byte : bytes) {
        auto fragment = std::make_unique<char>(byte);
        ASSERT_EQ(
            attachment.append_user_data(fragment.get(), 1, [](void* data) { delete static_cast<char*>(data); }), 0
        );
        fragment.release();
    }
    ASSERT_EQ(attachment.backing_block_num(), bytes.size());
    std::string error;
    EXPECT_EQ(TaskStream::ReadInputSize(controller, 65536, error), 65536U);
    EXPECT_TRUE(error.empty());
    EXPECT_EQ(attachment.to_string(), bytes);
    EXPECT_EQ(attachment.backing_block_num(), bytes.size());
    attachment.pop_back(1);
    EXPECT_FALSE(TaskStream::ReadInputSize(controller, 65536, error));
    EXPECT_FALSE(error.empty());
    attachment.clear();
    attachment.append(bytes);
    attachment.append("\x80", 1);
    EXPECT_FALSE(TaskStream::ReadInputSize(controller, 65536, error));
}

TEST_F(TaskStreamTest, BinaryEncodingTransfersOpaqueInputAndResultAndReleasesSession)
{
    m_service->encoding = PayloadEncoding::kBinary;
    const std::string bytes("\0\1\xff\0", 4);
    auto call = Open(bytes);
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    auto outcome = call.result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<TaskSuccess>(outcome.value).resultEncoding, PayloadEncoding::kBinary);
    EXPECT_EQ(Bytes(std::move(outcome)), bytes);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(m_service->calls.load(), 1);
    EXPECT_EQ(call.notifications->load(), 1);
}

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

TEST_F(TaskStreamTest, BoundContractMustMatchEveryFrozenRequestFieldBeforeInputStarts)
{
    auto call = Open("abc");
    ASSERT_TRUE(call.session->BindContract(call.contract));
    auto changed = call.contract;
    changed.request.requestId = GenerateUuidV4();
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    changed.request.inputSize = std::nullopt;
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    changed.selection.release.version = "invalid-version";
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    changed.inputEncoding = PayloadEncoding::kUnspecified;
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    changed.pluginInstanceId = "invalid-instance";
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    --changed.request.maxInputSize;
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    --changed.request.maxResultSize;
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    changed.request.deadline -= 1ms;
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    changed.selection.operation = "different";
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    changed.outputEncoding = PayloadEncoding::kProtobuf;
    EXPECT_FALSE(call.session->BindContract(changed));
    changed = call.contract;
    changed.pluginInstanceId = GenerateUuidV4();
    EXPECT_FALSE(call.session->BindContract(changed));

    call.session->StartInput();
    EXPECT_FALSE(call.session->BindContract(call.contract));
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(Bytes(call.result.get()), "abc");
    EXPECT_EQ(call.notifications->load(), 1);
}

TEST_F(TaskStreamTest, MissingRoleResponsibilityRejectsBeforeAnyStreamIsRegistered)
{
    const auto contract = Contract(GenerateUuidV4(), m_instance, 0);
    brpc::Controller controller;
    EXPECT_THROW(
        test::TaskStreamTestPeer::CreateSource(*m_client, controller, contract, payload::Payload{}, {}),
        std::invalid_argument
    );
    EXPECT_THROW(m_serverStreams->Accept(controller, contract, {}), std::invalid_argument);
    TaskRelay relay;
    EXPECT_THROW(relay.Accept(controller, contract, {}), std::invalid_argument);
    EXPECT_EQ(m_client->Snapshot().sessions, 0U);
    EXPECT_EQ(m_serverStreams->Snapshot().sessions, 0U);
    EXPECT_EQ(relay.Snapshot().sessions, 0U);
}

TEST_F(TaskStreamTest, RejectedOwnedHandshakeNotifiesAndReleasesSourceCaptureOnce)
{
    auto calls = std::make_shared<std::atomic<int>>(0);
    auto capture = std::make_shared<int>(0);
    std::weak_ptr<int> released = capture;
    TaskStreamSourceCallbacks callbacks;
    callbacks.complete = [capture, calls](TaskOutcome outcome) {
        ++*calls;
        EXPECT_FALSE(outcome.IsSucceeded());
        EXPECT_TRUE(outcome.WasNotStarted());
    };
    capture.reset();
    const auto* unsupportedMethod = test_stream::StreamTestService::descriptor()->FindMethodByName("Open");
    ASSERT_NE(unsupportedMethod, nullptr);
    auto contract = Contract(GenerateUuidV4(), m_instance, 0);
    contract.request.deadline = Clock::now() + 1s;
    const auto taskId = GenerateUuidV4();
    BoundExecution execution;
    execution.assignment = {
        contract.selection,
        {taskId, taskId, GenerateUuidV4(), GenerateUuidV4(), contract.pluginInstanceId},
        contract.request.requestId,
        contract.outputEncoding
    };
    execution.deadline = contract.request.deadline;
    auto session = m_client->Invoke({}, *unsupportedMethod, std::move(execution), contract, std::move(callbacks));
    EXPECT_FALSE(session);
    EXPECT_EQ(calls->load(), 1);
    EXPECT_TRUE(released.expired());
    EXPECT_TRUE(m_client->WaitDrained(0ms));
    EXPECT_EQ(m_service->calls.load(), 0);
}

TEST_F(TaskStreamTest, ClosedSessionReleasesCompleteCaptureAfterClosedCallbackTail)
{
    struct Capture
    {
        std::function<void()> onDestroy;
        ~Capture()
        {
            if (onDestroy) {
                onDestroy();
            }
        }
    };
    auto destroyed = std::make_shared<std::atomic<int>>(0);
    auto capture = std::make_shared<Capture>();
    std::weak_ptr<Capture> released = capture;
    auto notified = std::make_shared<std::promise<void>>();
    auto notification = notified->get_future();
    auto closed = std::make_shared<std::promise<void>>();
    auto closure = closed->get_future();
    std::promise<void> release;
    auto releaseTail = release.get_future().share();
    TaskStreamSourceCallbacks callbacks;
    callbacks.complete = [capture, notified](TaskOutcome) { notified->set_value(); };
    callbacks.closed = [closed, releaseTail] {
        closed->set_value();
        releaseTail.wait();
    };
    const auto contract = Contract(GenerateUuidV4(), m_instance, 0);
    brpc::Controller controller;
    auto session = test::TaskStreamTestPeer::CreateSource(
        *m_client, controller, contract, payload::Payload{}, std::move(callbacks)
    );
    ASSERT_TRUE(session);
    capture->onDestroy = [weakSession = std::weak_ptr<TaskStream::Session>(session), contract, destroyed] {
        if (const auto owner = weakSession.lock()) {
            // 释放捕获可以重入会话；若仍在会话锁内销毁，这一检查会阻塞。
            EXPECT_FALSE(owner->BindContract(contract));
        }
        ++*destroyed;
    };
    capture.reset();
    session->Cancel();
    EXPECT_EQ(notification.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(closure.wait_for(1s), std::future_status::ready);
    EXPECT_FALSE(released.expired());
    EXPECT_FALSE(m_client->WaitDrained(20ms));
    release.set_value();
    EXPECT_TRUE(m_client->WaitDrained(1s));
    EXPECT_TRUE(released.expired());
    EXPECT_EQ(destroyed->load(), 1);
    EXPECT_FALSE(session->BindContract(contract));
}

TEST_F(TaskStreamTest, SourceBuildsTheOnlyInputHeaderFromItsOwnedPayload)
{
    auto contract = Contract(GenerateUuidV4(), m_instance, 3);
    contract.request.inputSize = 999;
    auto completed = std::make_shared<std::promise<TaskOutcome>>();
    auto result = completed->get_future();
    TaskStreamSourceCallbacks callbacks;
    callbacks.complete = [completed](TaskOutcome outcome) { completed->set_value(std::move(outcome)); };
    brpc::Controller controller;
    auto session = test::TaskStreamTestPeer::CreateSource(
        *m_client, controller, contract, payload::Payload("abc"), std::move(callbacks)
    );
    ASSERT_TRUE(session);
    std::string error;
    EXPECT_EQ(TaskStream::ReadInputSize(controller, 8 * payload::kChunkBytes, error), 3U);
    test_stream::OpenRequest request;
    request.set_request_id(contract.request.requestId);
    request.set_timeout(1000);
    test_stream::OpenResponse response;
    test_stream::StreamTestService_Stub stub(m_channel.get());
    stub.Open(&controller, &request, &response, nullptr);
    ASSERT_FALSE(controller.Failed()) << controller.ErrorText();
    ASSERT_TRUE(response.accepted());
    session->StartInput();
    ASSERT_EQ(result.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(Bytes(result.get()), "abc");
    EXPECT_EQ(m_service->calls.load(), 1);
    EXPECT_TRUE(m_client->WaitDrained(1s));
}

TEST_F(TaskStreamTest, LargeInputAndResultUseOwnedBodiesAcrossChunks)
{
    const std::string bytes(3 * payload::kChunkBytes + 17, 'x');
    auto call = Open(bytes);
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    auto result = call.result.get();
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_TRUE(m_service->inputWasMemory.load());
    EXPECT_TRUE(std::get<TaskSuccess>(result.value).result.IsMemory());
    EXPECT_EQ(Bytes(std::move(result)), bytes);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
    EXPECT_EQ(m_client->Snapshot().outgoingSize, 0U);
    EXPECT_EQ(m_client->Snapshot().receivers, 0U);
}

enum class AdoptedResultMode
{
    kDelivered,
    kCancelled,
    kOverLimit,
    kReceiverRejects,
};
class AdoptedResultStreamTest : public TaskStreamTest, public ::testing::WithParamInterface<AdoptedResultMode>
{
};

TEST_P(AdoptedResultStreamTest, UsesExistingStreamAndReleasesExactlyOnce)
{
    struct Result
    {
        std::string bytes;
        std::shared_ptr<std::atomic<unsigned int>> releases;
        ~Result() { ++*releases; }
    };
    const auto mode = GetParam();
    m_service->deferResult = true;
    auto entered = m_service->Entered();
    TaskPayloadReceiverFactory receiveResult;
    if (mode == AdoptedResultMode::kReceiverRejects) {
        receiveResult = [](PayloadEncoding,
                           std::size_t) -> std::variant<payload::PayloadReceiver, storage::FileFailure> {
            return storage::FileFailure{storage::FileCode::kStorageError, "测试接收结果失败"};
        };
    }
    auto call = Open("input", 2s, std::move(receiveResult));
    ASSERT_TRUE(call.session);
    call.session->StartInput();
    ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
    if (mode == AdoptedResultMode::kCancelled) {
        call.session->Cancel();
    }
    const auto resultSize =
        mode == AdoptedResultMode::kOverLimit ? m_service->resultLimit + 1 : 5 * payload::kChunkBytes + 17;
    auto releases = std::make_shared<std::atomic<unsigned int>>(0);
    auto owned = std::make_unique<Result>(std::string(resultSize, 'r'), releases);
    owned->bytes[payload::kChunkBytes] = '\0';
    const std::string_view original(owned->bytes);
    auto result = payload::Payload::AdoptMemory(
        original,
        payload::Payload::MemoryOwner(owned.release(), [](void* owner) noexcept { delete static_cast<Result*>(owner); })
    );
    ASSERT_EQ(result.MemoryBytes().data(), original.data());
    m_service->ReleaseResult(std::move(result));
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    auto outcome = call.result.get();
    if (mode == AdoptedResultMode::kDelivered) {
        ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
        std::string expected(resultSize, 'r');
        expected[payload::kChunkBytes] = '\0';
        EXPECT_EQ(Bytes(std::move(outcome)), expected);
    } else {
        EXPECT_FALSE(outcome.IsSucceeded());
        if (mode == AdoptedResultMode::kCancelled) {
            EXPECT_EQ(outcome.Code(), ExecutionCode::kCancelled);
        } else if (mode == AdoptedResultMode::kOverLimit) {
            EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
        }
    }
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
    EXPECT_EQ(releases->load(), 1U);
    EXPECT_EQ(m_serverStreams->Snapshot().outgoingSize, 0U);
}

INSTANTIATE_TEST_SUITE_P(
    ResultOwnership, AdoptedResultStreamTest,
    ::testing::Values(
        AdoptedResultMode::kDelivered, AdoptedResultMode::kCancelled, AdoptedResultMode::kOverLimit,
        AdoptedResultMode::kReceiverRejects
    )
);

TEST_F(TaskStreamTest, FourMiBMessageLimitAllowsLargerCompleteInputAndResultAcrossChunks)
{
    const auto previousLimit = brpc::FLAGS_max_body_size;
    const test::ScopeExit restoreLimit([&] {
        // 失败路径同样先排空流，避免仍在接收时恢复进程全局解析上限。
        m_client->Close();
        m_serverStreams->Close();
        test::RequireTestDrain(m_client->WaitDrained(2s), "消息上限测试客户端");
        test::RequireTestDrain(m_serverStreams->WaitDrained(2s), "消息上限测试服务端");
        brpc::FLAGS_max_body_size = previousLimit;
    });
    brpc::FLAGS_max_body_size = 4U * 1024 * 1024;
    std::string bytes(5U * 1024 * 1024 + 17, '\0');
    for (std::size_t index = 0; index < bytes.size(); ++index) {
        bytes[index] = static_cast<char>(index % 251);
    }
    auto call = Open(bytes);
    ASSERT_TRUE(call.session);
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    auto result = call.result.get();
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(Bytes(std::move(result)), bytes);
    EXPECT_EQ(m_service->calls.load(), 1);
    EXPECT_EQ(call.notifications->load(), 1);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
    EXPECT_EQ(m_clientFiles->UsedSize(), 0U);
    EXPECT_EQ(m_client->Snapshot().outgoingSize, 0U);
    EXPECT_EQ(m_client->Snapshot().receivers, 0U);
}

TEST_F(TaskStreamTest, EmptyAndMultiChunkInputsRemainHot)
{
    const std::array<std::size_t, 3> sizes{0, payload::kChunkBytes - 1, payload::kChunkBytes};
    for (const auto size : sizes) {
        SCOPED_TRACE(size);
        auto call = Open(std::string(size, 'x'));
        ASSERT_TRUE(call.session);
        call.session->StartInput();
        ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
        EXPECT_TRUE(m_service->inputWasMemory.load());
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
    EXPECT_EQ(m_clientFiles->UsedSize(), 0U);
}

TEST_F(TaskStreamTest, WrongOutputEncodingIsRejectedBeforeSuccessfulMetadataIsPublished)
{
    m_service->wrongEncoding = true;
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(call.result.get().IsSucceeded());
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
    EXPECT_EQ(m_clientFiles->UsedSize(), 0U);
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
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
}

TEST_F(TaskStreamTest, ResultFileReservationFailureKeepsItsDiagnostic)
{
    storage::FileStoreOptions options;
    options.directory = m_directory / "limited";
    options.minFreeSize = 0;
    options.maxTotalSize = kSampleBytes + 1;
    options.maxFileSize = options.maxTotalSize;
    auto files = std::make_shared<storage::FileStore>(options);
    ASSERT_FALSE(files->Reserve("occupied", options.maxFileSize));
    auto call = Open(std::string(kSampleBytes + 1, 'x'), 2s, [files](PayloadEncoding, std::size_t length) {
        return payload::PayloadReceiver::Begin(length, length, *files, payload::PayloadResidence::kCold);
    });
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    const auto result = call.result.get();
    EXPECT_EQ(result.Code(), ExecutionCode::kUnavailable);
    EXPECT_TRUE(result.ExecutionMayContinue());
    EXPECT_EQ(std::get<execution_contract::ExecutionFailure>(result.value).diagnostics, "结果存储总额度不足");
    EXPECT_EQ(m_service->calls.load(), 1);
    EXPECT_EQ(files->UsedSize(), options.maxFileSize);
    files->Release("occupied");
    EXPECT_EQ(files->UsedSize(), 0U);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(m_client->Snapshot().receivers, 0U);
}

TEST_F(TaskStreamTest, ResultFileCreationFailureKeepsItsCodeAndReleasesReservation)
{
    // Store 仍持有目录 FD；移除测试专属空目录，使后续 openat 确定失败。
    ASSERT_TRUE(std::filesystem::remove(m_directory / "client" / ".DcpResultOwner"));
    ASSERT_TRUE(std::filesystem::remove(m_directory / "client"));
    auto call = Open(std::string(kSampleBytes + 1, 'x'), 2s, [this](PayloadEncoding, std::size_t length) {
        return payload::PayloadReceiver::Begin(length, length, *m_clientFiles, payload::PayloadResidence::kCold);
    });
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    const auto result = call.result.get();
    EXPECT_EQ(result.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_TRUE(result.ExecutionMayContinue());
    EXPECT_FALSE(std::get<execution_contract::ExecutionFailure>(result.value).diagnostics.empty());
    EXPECT_EQ(m_service->calls.load(), 1);
    const auto snapshot = m_clientFiles->Snapshot();
    EXPECT_EQ(snapshot.usedSize, 0U);
    EXPECT_EQ(snapshot.reservedSize, 0U);
    EXPECT_EQ(snapshot.entries, 0U);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(m_client->Snapshot().receivers, 0U);
}

TEST_F(TaskStreamTest, CancelKeepsLateCallbackSafeAndDoesNotRepeatCompletion)
{
    m_service->deferResult = true;
    auto entered = m_service->Entered();
    auto call = Open(std::string(payload::kChunkBytes, 'x'));
    call.session->StartInput();
    ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_service->inputWasMemory.load());
    EXPECT_EQ(m_service->RetainedInputBytes(), payload::kChunkBytes);
    call.session->Cancel();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(call.result.get().Code(), ExecutionCode::kCancelled);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_EQ(m_service->RetainedInputBytes(), payload::kChunkBytes);
    m_service->ReleaseResult();
    EXPECT_EQ(m_service->RetainedInputBytes(), 0U);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
}

TEST_F(TaskStreamTest, LocalResultCapacityRejectsAsUnavailableAndPreservesSingleDelivery)
{
    auto call = Open(
        "abc", 2s,
        [](PayloadEncoding, std::size_t) -> std::variant<payload::PayloadReceiver, storage::FileFailure> {
            return storage::FileFailure{storage::FileCode::kCapacity, "调用方结果缓存容量不足"};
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
    EXPECT_EQ(m_clientFiles->UsedSize(), 0U);
}

TEST_F(TaskStreamTest, ResultFactoryMayCancelImmediatelyWithoutSessionLockDeadlock)
{
    auto call = Open("abc", 2s, [this](PayloadEncoding, std::size_t bytes) {
        m_client->Close();
        return payload::PayloadReceiver::Begin(bytes, bytes, *m_clientFiles);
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
    auto contract = Contract(id, m_instance, 0);
    brpc::Controller controller;
    TaskStreamSourceCallbacks callbacks;
    callbacks.complete = [&](TaskOutcome) {
        entered.set_value();
        released.wait();
    };
    auto session = test::TaskStreamTestPeer::CreateSource(
        *m_client, controller, contract, payload::Payload{}, std::move(callbacks)
    );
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
    auto contract = Contract(GenerateUuidV4(), m_instance, 3);
    TaskStreamSourceCallbacks callbacks;
    callbacks.complete = [promise](TaskOutcome result) { promise->set_value(std::move(result)); };
    auto second = test::TaskStreamTestPeer::CreateSource(
        *m_client, controller, contract, payload::Payload("abc"), std::move(callbacks)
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
    EXPECT_EQ(m_client->Snapshot().outgoingSize, 0U);
    EXPECT_EQ(m_service->calls.load(), 0);
}

TEST_F(TaskStreamTest, RelayHandshakeOnlyTightensDeadlineAndKeepsOrdinaryRebindingExact)
{
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    auto checked = std::make_shared<std::atomic<int>>(0);
    hop.service.beforeBinding = [checked](TaskRelay::Session& session, TaskStreamContract& contract) {
        auto changed = contract;
        changed.request.deadline += 1ms;
        EXPECT_FALSE(session.BindHandshakeContract(changed));
        changed = contract;
        changed.request.deadline = Clock::now() - 1ms;
        EXPECT_FALSE(session.BindHandshakeContract(changed));
        changed = contract;
        changed.pluginInstanceId = GenerateUuidV4();
        EXPECT_FALSE(session.BindHandshakeContract(changed));
        changed = contract;
        changed.outputEncoding = PayloadEncoding::kBinary;
        EXPECT_FALSE(session.BindHandshakeContract(changed));
        changed = contract;
        --changed.request.maxResultSize;
        EXPECT_FALSE(session.BindHandshakeContract(changed));
        changed = contract;
        changed.request.requestId = GenerateUuidV4();
        EXPECT_FALSE(session.BindHandshakeContract(changed));
        changed = contract;
        changed.selection.release.version = "2.0.0";
        EXPECT_FALSE(session.BindHandshakeContract(changed));

        const auto original = contract;
        contract.request.deadline -= 1ms;
        EXPECT_TRUE(session.BindHandshakeContract(contract));
        EXPECT_FALSE(session.BindContract(original));
        EXPECT_TRUE(session.BindContract(contract));
        ++*checked;
    };
    hop.service.afterHandshake = [checked](TaskRelay::Session& session, const TaskStreamContract& contract) {
        EXPECT_FALSE(session.BindHandshakeContract(contract));
        ++*checked;
    };
    brpc::ChannelOptions options;
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(Bytes(call.result.get()), "abc");
    EXPECT_TRUE(hop.service.relay.WaitDrained(2s));
    EXPECT_EQ(checked->load(), 2);
}

TEST_F(TaskStreamTest, ChildContractBindsOnceWithoutChangingRequestOrExistingSelectionConstraints)
{
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    hop.service.awaitSelection = true;
    auto checked = std::make_shared<std::atomic<int>>(0);
    hop.service.beforeBinding = [checked](TaskRelay::Session& session, TaskStreamContract& contract) {
        // 两端均已连接，但待选合同不能开放正文。
        EXPECT_FALSE(session.ConfirmHandshake());
        auto changed = contract;
        changed.request.requestId = GenerateUuidV4();
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.request.inputSize = std::nullopt;
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.request.deadline += 1ms;
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.request.deadline = Clock::now() - 1ms;
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.selection.release.version = "invalid-version";
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.pluginInstanceId = "invalid-instance";
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.selection.release.pluginId = "different.plugin";
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.selection.operation = "different";
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.inputEncoding = PayloadEncoding::kUnspecified;
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.inputEncoding = PayloadEncoding::kProtobuf;
        changed.outputEncoding = PayloadEncoding::kUnspecified;
        EXPECT_FALSE(session.BindContract(changed));

        changed = contract;
        changed.request.maxResultSize = 0;
        EXPECT_FALSE(session.BindContract(changed));
        contract.request.maxResultSize = 16;
        contract.request.deadline -= 1ms;
        EXPECT_TRUE(session.BindContract(contract));
        EXPECT_TRUE(session.BindContract(contract));
        changed = contract;
        --changed.request.maxResultSize;
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.selection.release.version = "2.0.0";
        EXPECT_FALSE(session.BindContract(changed));
        changed = contract;
        changed.request.deadline -= 1ms;
        EXPECT_FALSE(session.BindContract(changed));
        ++*checked;
    };
    hop.service.afterHandshake = [checked](TaskRelay::Session& session, const TaskStreamContract& contract) {
        EXPECT_FALSE(session.BindContract(contract));
        EXPECT_FALSE(session.ObserveDelivery([](TaskReport) {}));
        EXPECT_FALSE(session.ObserveResultReceived([](TaskReport) {}));
        EXPECT_FALSE(session.SetFailurePolicy([](TaskReport report) { return report; }));
        ++*checked;
    };
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(Bytes(call.result.get()), "abc");
    EXPECT_TRUE(hop.service.relay.WaitDrained(2s));
    EXPECT_EQ(checked->load(), 2);
    ASSERT_EQ(hop.service.Reports().size(), 1U);
    EXPECT_TRUE(hop.service.Reports().front().IsSucceeded());
    EXPECT_EQ(m_service->calls.load(), 1);
}

TEST_F(TaskStreamTest, FirstChildBindingUsesInstanceLimitWithoutAParentBudgetCeiling)
{
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    hop.service.awaitSelection = true;
    auto bound = std::make_shared<std::atomic<bool>>(false);
    hop.service.beforeBinding = [bound](TaskRelay::Session& session, TaskStreamContract& contract) {
        // 所选实例的固定配置可同时收紧输入容量、放宽结果上限，实际输入仍为3字节。
        contract.request.maxInputSize /= 2;
        contract.request.maxResultSize *= 2;
        bound->store(session.BindContract(contract));
    };
    brpc::ChannelOptions options;
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(Bytes(call.result.get()), "abc");
    EXPECT_TRUE(bound->load());
    hop.service.relay.Close();
    EXPECT_TRUE(hop.service.relay.WaitDrained(2s));
}

TEST_F(TaskStreamTest, ResultAboveFinalChildBudgetIsRejectedBeforeReceiverAllocation)
{
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    hop.service.awaitSelection = true;
    hop.service.beforeBinding = [](TaskRelay::Session&, TaskStreamContract& contract) {
        contract.request.maxResultSize = 2;
    };
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    std::atomic<int> allocations{0};
    auto call = Open("abc", 2s, [&](PayloadEncoding, std::size_t bytes) {
        ++allocations;
        return payload::PayloadReceiver::Begin(bytes, bytes, *m_clientFiles);
    });
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(call.result.get().IsSucceeded());
    EXPECT_EQ(allocations.load(), 0);
    EXPECT_EQ(m_service->calls.load(), 1);
    EXPECT_TRUE(hop.service.relay.WaitDrained(2s));
}

TEST_F(TaskStreamTest, TwoRelayHopsForwardLargeBodiesWithoutIntermediateFiles)
{
    const auto finalEndpoint = "127.0.0.1:" + std::to_string(m_server.listen_address().port);
    RelayHop first(finalEndpoint, m_instance);
    RelayHop second(first.Endpoint(), m_instance);
    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(second.Endpoint().c_str(), &options), 0);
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
        EXPECT_EQ(std::get<TaskDelivered>(reports.front().value).size, bytes.size());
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
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    auto call = Open(std::string(payload::kChunkBytes, 'c'));
    call.session->StartInput();
    ASSERT_EQ(entered.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_service->inputWasMemory.load());
    call.session->Cancel();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    EXPECT_FALSE(call.result.get().IsSucceeded());
    EXPECT_TRUE(hop.service.relay.WaitDrained(2s));
    const auto reports = hop.service.Reports();
    ASSERT_EQ(reports.size(), 1U);
    EXPECT_FALSE(reports.front().IsSucceeded());
    EXPECT_EQ(m_service->RetainedInputBytes(), payload::kChunkBytes);
    m_service->ReleaseResult();
    EXPECT_EQ(m_service->RetainedInputBytes(), 0U);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
    EXPECT_EQ(call.notifications->load(), 1);
}

TEST_F(TaskStreamTest, RelayCloseDeliversStoppingInsteadOfDisguisingItAsTransportFailure)
{
    m_service->deferResult = true;
    auto entered = m_service->Entered();
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    brpc::ChannelOptions options;
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    auto call = Open("abc");
    call.session->StartInput();
    ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
    hop.service.relay.Close();
    ASSERT_EQ(call.result.wait_for(1s), std::future_status::ready);
    EXPECT_EQ(call.result.get().Code(), ExecutionCode::kStopping);
    EXPECT_EQ(call.notifications->load(), 1);
    EXPECT_TRUE(hop.service.relay.WaitDrained(500ms));
    m_service->ReleaseResult();
}

TEST_F(TaskStreamTest, RelayCloseDrainsBothEndpointsWhenUpstreamNeverAcknowledges)
{
    m_service->deferResult = true;
    auto entered = m_service->Entered();
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    brpc::ChannelOptions options;
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    auto call = OpenRaw(3, 10s);
    RawData(call, "abc");
    dcp::task::TaskStreamFrame end;
    end.set_input_finished(true);
    RawControl(call, end);
    ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
    hop.service.relay.Close();
    EXPECT_TRUE(hop.service.relay.WaitDrained(500ms));
    EXPECT_EQ(call.closed.wait_for(500ms), std::future_status::ready);
    const auto reports = hop.service.Reports();
    ASSERT_EQ(reports.size(), 1U);
    EXPECT_EQ(reports.front().Code(), ExecutionCode::kStopping);
    m_service->ReleaseResult();
}

TEST_F(TaskStreamTest, LateInputCannotCloseTheRelayBeforeItsStoppingFactIsWritten)
{
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    auto entered = std::make_shared<std::promise<void>>();
    auto classifying = entered->get_future();
    std::promise<void> release;
    auto allowed = release.get_future().share();
    auto policies = std::make_shared<std::atomic<int>>(0);
    hop.service.beforeBinding = [entered, allowed, policies](TaskRelay::Session& session, TaskStreamContract&) {
        EXPECT_TRUE(session.SetFailurePolicy([entered, allowed, policies](TaskReport report) {
            EXPECT_EQ(report.Code(), ExecutionCode::kStopping);
            if (++*policies == 1) {
                entered->set_value();
                allowed.wait();
            }
            return report;
        }));
    };
    brpc::ChannelOptions options;
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    std::future<void> stopping;
    auto call = OpenRaw(0, 10s);
    bool released = false;
    test::ScopeExit cleanup([&] {
        if (!released) {
            release.set_value();
        }
        if (stopping.valid()) {
            stopping.get();
        }
    });
    stopping = std::async(std::launch::async, [&] { hop.service.relay.Close(); });
    ASSERT_EQ(classifying.wait_for(1s), std::future_status::ready);
    // 政策门控保证停止事实尚未写出；此时在途旧输入事件不能被当作它的 ACK。
    dcp::task::TaskStreamFrame lateInput;
    lateInput.set_input_finished(true);
    RawControl(call, lateInput);
    EXPECT_EQ(call.closed.wait_for(10ms), std::future_status::timeout);
    release.set_value();
    released = true;
    stopping.get();
    EXPECT_TRUE(hop.service.relay.WaitDrained(500ms));
    EXPECT_EQ(call.closed.wait_for(500ms), std::future_status::ready);
    EXPECT_EQ(policies->load(), 1);
    const auto reports = hop.service.Reports();
    ASSERT_EQ(reports.size(), 1U);
    EXPECT_EQ(reports.front().Code(), ExecutionCode::kStopping);
    EXPECT_EQ(m_service->calls.load(), 0);
}

TEST_F(TaskStreamTest, RelayCancellationDrainsBothEndpointsWhenUpstreamNeverAcknowledges)
{
    m_service->deferResult = true;
    auto entered = m_service->Entered();
    RelayHop hop("127.0.0.1:" + std::to_string(m_server.listen_address().port), m_instance);
    std::function<void()> cancel;
    hop.service.afterHandshake = [&cancel](TaskRelay::Session& session, const TaskStreamContract&) {
        cancel = session.Cancellation();
    };
    brpc::ChannelOptions options;
    options.max_retry = 0;
    m_channel = std::make_unique<brpc::Channel>();
    ASSERT_EQ(m_channel->Init(hop.Endpoint().c_str(), &options), 0);
    auto call = OpenRaw(3, 10s);
    RawData(call, "abc");
    dcp::task::TaskStreamFrame end;
    end.set_input_finished(true);
    RawControl(call, end);
    ASSERT_EQ(entered.wait_for(1s), std::future_status::ready);
    ASSERT_TRUE(cancel);
    cancel();
    EXPECT_TRUE(hop.service.relay.WaitDrained(500ms));
    EXPECT_EQ(call.closed.wait_for(500ms), std::future_status::ready);
    const auto reports = hop.service.Reports();
    ASSERT_EQ(reports.size(), 1U);
    EXPECT_EQ(reports.front().Code(), ExecutionCode::kCancelled);
    m_service->ReleaseResult();
}

TEST_F(TaskStreamTest, FragmentedBodyWithSeparateTagAndEmptyFramePreservesCompleteInput)
{
    auto received = std::make_shared<std::promise<std::string>>();
    auto input = received->get_future();
    m_service->inspectInput = [received](const std::string& bytes) { received->set_value(bytes); };
    const std::array<std::string, 4> fragments{
        std::string(1, '\0'), "正文首段", std::string(payload::kChunkBytes / 2, 'x'), std::string("\0tail", 5)
    };
    const auto expected = fragments[1] + fragments[2] + fragments[3];
    auto call = OpenRaw(expected.size());
    RawData(call, {});
    butil::IOBuf packet;
    for (const auto& fragment : fragments) {
        auto block = std::make_unique<char[]>(fragment.size());
        std::copy(fragment.begin(), fragment.end(), block.get());
        ASSERT_EQ(
            packet.append_user_data(
                block.get(), fragment.size(), [](void* data) { delete[] static_cast<char*>(data); }
            ),
            0
        );
        block.release();
    }
    ASSERT_EQ(packet.backing_block_num(), fragments.size());
    ASSERT_EQ(brpc::StreamWrite(call.id, packet), 0);
    EXPECT_EQ(packet.to_string(), fragments[0] + expected);
    dcp::task::TaskStreamFrame finished;
    finished.set_input_finished(true);
    RawControl(call, finished);
    ASSERT_EQ(input.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(input.get(), expected);
    EXPECT_EQ(m_service->calls.load(), 1);
    brpc::StreamClose(call.id);
    EXPECT_EQ(call.closed.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
}

TEST_F(TaskStreamTest, MemorySendAndFileReceiveDoNotRequireASecondBodyBuffer)
{
    std::string bytes(payload::kChunkBytes + 17, 'x');

    TaskStreamOptions options{m_clientFiles};

    m_client = std::make_unique<TaskStream>(std::move(options));
    bytes.front() = '\0';
    bytes[payload::kChunkBytes - 1] = 'a';
    bytes[payload::kChunkBytes] = 'b';
    bytes.back() = '\0';
    auto call = Open(bytes, 2s, [this](PayloadEncoding, std::size_t length) {
        return payload::PayloadReceiver::Begin(length, length, *m_clientFiles, payload::PayloadResidence::kCold);
    });
    ASSERT_TRUE(call.session);
    call.session->StartInput();
    ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
    auto outcome = call.result.get();
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_FALSE(std::get<TaskSuccess>(outcome.value).result.IsMemory());
    EXPECT_EQ(Bytes(std::move(outcome)), bytes);
    EXPECT_TRUE(m_client->WaitDrained(2s));
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(call.notifications->load(), 1);
    EXPECT_EQ(m_clientFiles->UsedSize(), 0U);
}

TEST_F(TaskStreamTest, BoundedResultMessagesKeepCompleteUtf8CharactersForSuccessAndFailure)
{
    const auto diagnostics = std::string(protocol::kMaxDiagnosticBytes - 1, 'd') + "中";
    for (const bool failed : {false, true}) {
        for (const std::size_t prefixBytes : {protocol::kMaxMessageBytes - 2, protocol::kMaxMessageBytes - 3}) {
            const auto prefix = std::string(prefixBytes, 'm');
            m_service->resultMessage = prefix + "中文";
            if (failed) {
                m_service->resultFailure = execution_contract::ExecutionFailure::Create(
                    ExecutionCode::kExecutionFailed, ExecutionFact::kMayContinue, diagnostics
                );
            } else {
                m_service->resultFailure.reset();
            }
            auto call = Open("正文");
            ASSERT_TRUE(call.session);
            call.session->StartInput();
            ASSERT_EQ(call.result.wait_for(2s), std::future_status::ready);
            auto outcome = call.result.get();
            EXPECT_EQ(outcome.IsSucceeded(), !failed) << outcome.message;
            const auto expected =
                prefixBytes + std::string("中").size() <= protocol::kMaxMessageBytes ? prefix + "中" : prefix;
            EXPECT_EQ(outcome.message, expected);
            if (failed) {
                ASSERT_TRUE(std::holds_alternative<execution_contract::ExecutionFailure>(outcome.value));
                EXPECT_EQ(
                    std::get<execution_contract::ExecutionFailure>(outcome.value).diagnostics,
                    diagnostics.substr(0, protocol::kMaxDiagnosticBytes)
                );
            } else {
                EXPECT_EQ(Bytes(std::move(outcome)), "正文");
            }
            EXPECT_TRUE(m_client->WaitDrained(2s));
            EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
            EXPECT_EQ(call.notifications->load(), 1);
        }
    }
}

TEST_F(TaskStreamTest, ShortInputNeverExecutesOrPublishesPartialInput)
{
    auto call = OpenRaw(3);
    RawData(call, "ab");
    dcp::task::TaskStreamFrame end;
    end.set_input_finished(true);
    RawControl(call, end);
    ASSERT_EQ(call.closed.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_service->calls.load(), 0);
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
}

TEST_F(TaskStreamTest, DuplicateInputHeaderDoesNotCreateAnotherReceiver)
{
    const auto bytes = payload::kChunkBytes;
    auto call = OpenRaw(bytes);
    EXPECT_EQ(m_serverStreams->Snapshot().receivers, 1U);
    RawHeader(call, bytes);
    ASSERT_EQ(call.closed.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_service->calls.load(), 0);
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
    EXPECT_EQ(m_serverStreams->Snapshot().receivers, 0U);
}

TEST_F(TaskStreamTest, ClosingPartialInputsReleasesReceiveCapacityForNewStreams)
{
    const auto receiveLimit = TaskStreamOptions{}.maxTransfers;
    std::vector<RawCall> calls;
    calls.reserve(receiveLimit);
    for (std::size_t index = 0; index < receiveLimit; ++index) {
        auto call = OpenRaw(2, 5s);
        RawData(call, "a");
        calls.push_back(std::move(call));
    }
    ASSERT_EQ(m_serverStreams->Snapshot().receivers, receiveLimit);
    const bool expectedAccepted = false;
    auto rejected = OpenRaw(2, 5s, expectedAccepted);
    EXPECT_EQ(m_serverStreams->Snapshot().receivers, receiveLimit);
    EXPECT_EQ(brpc::StreamClose(rejected.id), 0);
    for (const auto& call : calls) {
        EXPECT_EQ(brpc::StreamClose(call.id), 0);
    }
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_serverStreams->Snapshot().receivers, 0U);
    EXPECT_EQ(m_service->calls.load(), 0);

    auto retry = Open("ab");
    ASSERT_TRUE(retry.session);
    retry.session->StartInput();
    ASSERT_EQ(retry.result.wait_for(2s), std::future_status::ready);
    EXPECT_EQ(Bytes(retry.result.get()), "ab");
}

TEST_F(TaskStreamTest, OversizedBlockRollsBackReservedInput)
{
    auto call = OpenRaw(payload::kChunkBytes + 1);
    RawData(call, std::string(payload::kChunkBytes + 1, 'x'));
    ASSERT_EQ(call.closed.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(m_serverStreams->WaitDrained(2s));
    EXPECT_EQ(m_service->calls.load(), 0);
    EXPECT_EQ(m_serverFiles->UsedSize(), 0U);
}
}  // namespace
}  // namespace dcp

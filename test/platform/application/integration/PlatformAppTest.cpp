#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include <brpc/protocol.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "contracts/PluginRegistration.h"
#include "infra/identity/Uuid.h"
#include "plugins/framework/application/PluginHostApp.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "support/ExecutionFixture.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/PortUtils.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"

namespace dcp {
class PlatformAppTestPeer
{
public:
    static TaskInvocationClient& ChildProxy(PlatformApp& app) { return app.ChildProxy(); }
};
namespace {
using namespace std::chrono_literals;
using Json = nlohmann::json;

class Echo final : public plugin::Plugin
{
public:
    explicit Echo(PluginAdvertisement publication)
        : plugin::Plugin(publication.contract, publication.displayName, publication.publishedLimits)
    {
    }
    dcp::plugin::ExecutorOutcome Execute(const plugin::ExecutionRequest& request, const plugin::PluginExecutionContext&)
        override
    {
        return dcp::plugin::ExecutorOutcome::Succeeded(request.Input());
    }
};

struct BlockedCompute
{
    std::promise<void> entered;
    std::promise<void> release;
    std::shared_future<void> released = release.get_future().share();
    bool hasReleased = false;
    void Release()
    {
        if (!hasReleased) {
            release.set_value();
            hasReleased = true;
        }
    }
};
class NonCooperativeEcho final : public plugin::Plugin
{
public:
    NonCooperativeEcho(PluginAdvertisement publication, std::shared_ptr<BlockedCompute> blocked)
        : plugin::Plugin(publication.contract, publication.displayName, publication.publishedLimits)
        , m_blocked(std::move(blocked))
    {
    }
    dcp::plugin::ExecutorOutcome Execute(const plugin::ExecutionRequest& request, const plugin::PluginExecutionContext&)
        override
    {
        m_blocked->entered.set_value();
        m_blocked->released.wait();
        return dcp::plugin::ExecutorOutcome::Succeeded(request.Input());
    }

private:
    std::shared_ptr<BlockedCompute> m_blocked;
};

class PlatformAppTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_directory = std::filesystem::temp_directory_path() / ("dcp-platform-" + GenerateUuidV4());
    }
    void TearDown() override { std::filesystem::remove_all(m_directory); }

    PlatformOptions Options(PlatformRole role = PlatformRole::kCombined)
    {
        PlatformOptions options;
        options.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        options.managedMemoryBytes = 1024ULL * 1024 * 1024;
        options.role = role;
        options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        options.httpPort = test::AllocateAvailablePort();
        options.projection.dbPath =
            m_directory / (options.rpcEndpoint.substr(options.rpcEndpoint.rfind(':') + 1) + ".db");
        options.payloadDirectory = m_directory / "temporary";
        return options;
    }

    void Exercise(PlatformApp& control, const PlatformOptions& options, const std::string& executionEndpoint)
    {
        PluginAdvertisement descriptor;
        descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
        descriptor.contract.release.pluginId = "test.platform";
        descriptor.displayName = "平台行为测试";
        descriptor.contract.release.version = "1.0";
        descriptor.contract.operations = {
            {"echo", execution_contract::PayloadEncoding::kProtobuf, execution_contract::PayloadEncoding::kProtobuf}
        };
        plugin::PluginProcessOptions pluginOptions;
        pluginOptions.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
        pluginOptions.managedMemoryBytes = 1024ULL * 1024 * 1024;
        pluginOptions.endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        pluginOptions.platformEndpoint = executionEndpoint;
        pluginOptions.heartbeatInterval = 100ms;
        pluginOptions.executionTimeout = 0ms;
        plugin::PluginHostApp host(pluginOptions, [descriptor](std::string&) {
            return std::make_unique<Echo>(descriptor);
        });
        std::string error;
        ASSERT_TRUE(host.Start(error)) << error;
        dcp::test::HttpClient http("127.0.0.1", options.httpPort);
        const auto limit = std::chrono::steady_clock::now() + 3s;
        bool discovered = false;
        while (std::chrono::steady_clock::now() < limit) {
            const auto response = http.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.platform");
            if (response.response && response.response->statusCode == 200) {
                discovered = true;
                break;
            }
            std::this_thread::sleep_for(10ms);
        }
        ASSERT_TRUE(discovered);
        const std::string payload("binary\0payload", 14);
        auto submitted = http.Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.platform/calculate", payload, "application/x-protobuf"
        );
        ASSERT_TRUE(submitted.response) << submitted.transportError;
        ASSERT_EQ(submitted.response->statusCode, 200) << submitted.response->body;
        EXPECT_EQ(submitted.response->body, payload);
        EXPECT_EQ(submitted.response->HeaderValue("Content-Type"), "application/x-protobuf");
        EXPECT_EQ(submitted.response->HeaderValue("Content-Length"), std::to_string(payload.size()));
        EXPECT_TRUE(submitted.response->HeaderValue("DCP-Plugin-Instance-Id").empty());
        EXPECT_TRUE(submitted.response->HeaderValue("DCP-Job-Id").empty());
        EXPECT_TRUE(control.IsRunning());
        EXPECT_TRUE(host.Stop());
    }

    std::filesystem::path m_directory;
    bool WaitStopped(PlatformApp& app)
    {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (std::chrono::steady_clock::now() < deadline) {
            if (app.Stop()) {
                return true;
            }
            std::this_thread::sleep_for(1ms);
        }
        return false;
    }
};

TEST_F(PlatformAppTest, ExecutionRoleDoesNotOpenOrCleanControlCache)
{
    auto controlOptions = Options(PlatformRole::kControl);
    controlOptions.payloadDirectory = m_directory / "control-cache";
    PlatformApp control(controlOptions);
    std::string error;
    ASSERT_TRUE(control.Start(error)) << error;
    auto executionOptions = Options(PlatformRole::kExecution);
    executionOptions.controlEndpoint = controlOptions.rpcEndpoint;
    std::ofstream(executionOptions.payloadDirectory) << "existing-cache-path";
    PlatformApp execution(executionOptions);
    ASSERT_TRUE(execution.Start(error)) << error;
    Exercise(control, controlOptions, executionOptions.rpcEndpoint);
    EXPECT_TRUE(execution.Stop());
    EXPECT_TRUE(control.Stop());
    std::ifstream untouched(executionOptions.payloadDirectory);
    std::string contents;
    untouched >> contents;
    EXPECT_EQ(contents, "existing-cache-path");
}

TEST_F(PlatformAppTest, FailedStopKeepsClosedComponentsAndRejectsRestartUntilActualExit)
{
    auto options = Options();
    options.shutdownTimeout = 50ms;
    PlatformApp app(options);
    std::string error;
    ASSERT_TRUE(app.Start(error));
    EXPECT_EQ(brpc::FLAGS_max_body_size, 4ULL * 1024 * 1024);
    const auto firstInstance = app.InstanceId();
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = "test.blocked";
    descriptor.displayName = "实际退出测试";
    descriptor.contract.release.version = "1.0.0";
    descriptor.contract.operations = {{"run", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    plugin::PluginProcessOptions process;
    process.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    process.managedMemoryBytes = 1024ULL * 1024 * 1024;
    process.endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    process.platformEndpoint = options.rpcEndpoint;
    process.heartbeatInterval = 100ms;
    process.executionTimeout = 0ms;
    auto blocked = std::make_shared<BlockedCompute>();
    plugin::PluginHostApp host(process, [descriptor, blocked](std::string&) {
        return std::make_unique<NonCooperativeEcho>(descriptor, blocked);
    });
    struct ReleaseGate
    {
        std::shared_ptr<BlockedCompute> state;
        ~ReleaseGate() { state->Release(); }
    } release{blocked};
    ASSERT_TRUE(host.Start(error));
    dcp::test::HttpClient http("127.0.0.1", options.httpPort);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    bool discovered = false;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto response = http.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.blocked");
        if (response.response && response.response->statusCode == 200) {
            discovered = true;
            break;
        }
        std::this_thread::sleep_for(5ms);
    }
    ASSERT_TRUE(discovered);
    auto invocation = std::async(std::launch::async, [&http] {
        return http.Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.blocked/calculate", "{}", "application/json"
        );
    });
    const auto entered = blocked->entered.get_future().wait_for(1s);
    if (entered != std::future_status::ready) {
        blocked->Release();
    }
    ASSERT_EQ(entered, std::future_status::ready);
    EXPECT_EQ(invocation.wait_for(20ms), std::future_status::timeout);
    EXPECT_FALSE(app.Stop());
    EXPECT_FALSE(app.IsRunning());
    EXPECT_EQ(app.InstanceId(), firstInstance);
    EXPECT_FALSE(app.Start(error));
    blocked->Release();
    bool stopped = false;
    while (std::chrono::steady_clock::now() < deadline && !stopped) {
        stopped = app.Stop();
    }
    EXPECT_TRUE(stopped);
    ASSERT_EQ(invocation.wait_for(1s), std::future_status::ready);
    const auto submitted = invocation.get();
    if (submitted.response) {
        EXPECT_EQ(submitted.response->statusCode, 503) << submitted.response->body;
    } else {
        EXPECT_NE(submitted.transportErrorCode, 0);
    }
    EXPECT_TRUE(host.Stop());
    ASSERT_TRUE(app.Start(error));
    EXPECT_NE(app.InstanceId(), firstInstance);
    EXPECT_TRUE(app.Stop());
}

TEST_F(PlatformAppTest, FailedStartRetainsUnfinishedExecutionUntilRollbackCanDrain)
{
    const auto controlOptions = Options(PlatformRole::kControl);
    PlatformApp control(controlOptions);
    std::string error;
    ASSERT_TRUE(control.Start(error)) << error;
    auto executionOptions = Options(PlatformRole::kExecution);
    executionOptions.controlEndpoint = controlOptions.rpcEndpoint;
    executionOptions.shutdownTimeout = 50ms;
    PluginAdvertisement descriptor;
    descriptor.publishedLimits = {1, 64, 64 * 1024 * 1024, 16 * 1024 * 1024, 64 * 1024 * 1024};
    descriptor.contract.release.pluginId = "test.start.rollback";
    descriptor.displayName = "启动回滚实际退出测试";
    descriptor.contract.release.version = "1.0.0";
    descriptor.contract.operations = {{"run", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    plugin::PluginProcessOptions process;
    process.memoryMaxBytes = 2ULL * 1024 * 1024 * 1024;
    process.managedMemoryBytes = 1024ULL * 1024 * 1024;
    process.endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    process.platformEndpoint = executionOptions.rpcEndpoint;
    process.heartbeatInterval = 100ms;
    process.executionTimeout = 0ms;
    auto blocked = std::make_shared<BlockedCompute>();
    plugin::PluginHostApp host(process, [descriptor, blocked](std::string&) {
        return std::make_unique<NonCooperativeEcho>(descriptor, blocked);
    });
    bool entered = false;
    std::future<test::HttpCallResult> invocation;
    executionOptions.failStartStage = [&](PlatformStartStage stage) {
        if (stage != PlatformStartStage::kReady) {
            return false;
        }
        std::string startError;
        EXPECT_TRUE(host.Start(startError)) << startError;
        dcp::test::HttpClient http("127.0.0.1", controlOptions.httpPort);
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        bool discovered = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = http.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.start.rollback");
            if (response.response && response.response->statusCode == 200) {
                discovered = true;
                break;
            }
            std::this_thread::sleep_for(5ms);
        }
        EXPECT_TRUE(discovered);
        invocation = std::async(std::launch::async, [port = controlOptions.httpPort] {
            test::HttpClient caller("127.0.0.1", port);
            return caller.Request(
                brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/test.start.rollback/calculate", "{}", "application/json"
            );
        });
        entered = blocked->entered.get_future().wait_for(1s) == std::future_status::ready;
        EXPECT_TRUE(entered);
        return true;
    };
    PlatformApp execution(executionOptions);
    struct ReleaseGate
    {
        std::shared_ptr<BlockedCompute> state;
        ~ReleaseGate() { state->Release(); }
    } release{blocked};
    EXPECT_FALSE(execution.Start(error));
    EXPECT_TRUE(entered);
    EXPECT_FALSE(execution.InstanceId().empty());
    EXPECT_FALSE(execution.IsRunning());
    EXPECT_FALSE(execution.Start(error));
    blocked->Release();
    bool clean = false;
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    while (!clean && std::chrono::steady_clock::now() < deadline) {
        clean = execution.Stop();
    }
    EXPECT_TRUE(clean);
    ASSERT_TRUE(invocation.valid());
    ASSERT_EQ(invocation.wait_for(1s), std::future_status::ready);
    const auto submitted = invocation.get();
    if (submitted.response) {
        EXPECT_EQ(submitted.response->statusCode, 503) << submitted.response->body;
    } else {
        EXPECT_NE(submitted.transportErrorCode, 0);
    }
    EXPECT_TRUE(host.Stop());
    EXPECT_TRUE(control.Stop());
}

TEST_F(PlatformAppTest, CombinedDispatchesLocallyAndRestartsWithNewIdentity)
{
    auto options = Options();
    PlatformApp app(options);
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto first = app.InstanceId();
    Exercise(app, options, options.rpcEndpoint);
    EXPECT_EQ(app.LocalDispatchCount(), 1U);
    app.Stop();
    app.Stop();
    EXPECT_FALSE(app.IsRunning());
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_NE(app.InstanceId(), first);
    app.Stop();
}

TEST_F(PlatformAppTest, FailedChildProxyTailDrainRetainsComponentsUntilCaptureDestruction)
{
    auto controlOptions = Options(PlatformRole::kControl);
    auto executionOptions = Options(PlatformRole::kExecution);
    executionOptions.controlEndpoint = controlOptions.rpcEndpoint;
    executionOptions.shutdownTimeout = 30ms;
    PlatformApp control(controlOptions);
    PlatformApp execution(executionOptions);
    std::string error;
    ASSERT_TRUE(control.Start(error)) << error;
    ASSERT_TRUE(execution.Start(error)) << error;
    const auto instance = execution.InstanceId();
    auto& proxy = PlatformAppTestPeer::ChildProxy(execution);
    std::promise<void> entered;
    std::promise<void> release;
    auto released = release.get_future().share();
    struct ReleaseOnExit
    {
        std::promise<void>& release;
        bool completed = false;
        void Complete()
        {
            if (!completed) {
                release.set_value();
                completed = true;
            }
        }
        ~ReleaseOnExit() { Complete(); }
    } releaseOnExit{release};
    struct TailCapture
    {
        TailCapture(std::promise<void>& notification, std::shared_future<void> release)
            : entered(notification)
            , released(std::move(release))
        {
        }
        std::promise<void>& entered;
        std::shared_future<void> released;
        ~TailCapture()
        {
            entered.set_value();
            EXPECT_EQ(released.wait_for(3s), std::future_status::ready);
        }
    };
    auto invocation = test::TestInvocation("");
    const auto caller = GenerateUuidV4();
    const auto streamDirectory = m_directory / "proxy-tail";
    storage::FileStoreOptions files;
    files.directory = streamDirectory;
    files.minFreeSize = 0;
    auto store = std::make_shared<storage::FileStore>(files);
    TaskStream streams({store});
    const TaskStreamChildRequest metadata{
        {invocation.assignment.requestId, 0, 1, 0, std::chrono::steady_clock::now() + 1s},
        {invocation.assignment.selection.release.pluginId, invocation.assignment.selection.operation},
        {caller, GenerateUuidV4(), execution.InstanceId()},
        control.InstanceId()
    };
    proxy.InvokeTaskAsync(
        metadata, payload::Payload(std::string{}), streams, {},
        [capture = std::make_shared<TailCapture>(entered, released)](TaskOutcome) {}
    );
    ASSERT_EQ(entered.get_future().wait_for(2s), std::future_status::ready);
    EXPECT_EQ(proxy.ActiveCalls(), 1U);
    EXPECT_FALSE(proxy.WaitDrained(1ms));
    EXPECT_FALSE(execution.Stop());
    EXPECT_EQ(execution.InstanceId(), instance);
    EXPECT_FALSE(execution.Start(error));
    releaseOnExit.Complete();
    EXPECT_TRUE(proxy.WaitDrained(2s));
    streams.Close();
    EXPECT_TRUE(streams.WaitDrained(2s));
    EXPECT_TRUE(WaitStopped(execution));
    ASSERT_TRUE(execution.Start(error)) << error;
    EXPECT_NE(execution.InstanceId(), instance);
    EXPECT_TRUE(execution.Stop());
    EXPECT_TRUE(control.Stop());
}

TEST_F(PlatformAppTest, RegistersIdempotentlyWithoutReverseRpcAndRejectsEndpointTakeover)
{
    PluginAdvertisement definition;
    definition.publishedLimits = test::kTestPublishedLimits;
    definition.contract.release = {"test.registration", "1.0"};
    definition.displayName = "主动登记";
    definition.contract.operations = {{"echo", PayloadEncoding::kJson, PayloadEncoding::kJson}};
    const auto capabilities = test::ConfigureSingleOperation(definition, "echo", 1024, 1024);
    const auto pluginInstance = GenerateUuidV4();
    // 端点没有监听程序；登记只能依据声明提交，不能向插件发起反向核验。
    const auto endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    auto options = Options();
    options.shutdownTimeout = 30ms;
    PlatformApp app(options);
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto platformInstance = app.InstanceId();
    const PluginRegistrationClientOptions client{options.rpcEndpoint, 2000};
    const auto transport = PreparePluginRegistration(client, {pluginInstance, endpoint, "主动登记", capabilities});
    const auto registered = transport.registerPlugin();
    ASSERT_TRUE(registered.transportSucceeded) << registered.message;
    ASSERT_TRUE(registered.accepted) << registered.message;
    const auto repeated = transport.registerPlugin();
    ASSERT_TRUE(repeated.transportSucceeded) << repeated.message;
    EXPECT_TRUE(repeated.accepted) << repeated.message;
    EXPECT_EQ(repeated.message, "幂等重复登记，不延长租约");

    auto changed = definition;
    changed.displayName = "改变冻结描述";
    const auto rejected =
        PreparePluginRegistration(
            client, {pluginInstance, endpoint, "主动登记", test::ConfigureSingleOperation(changed, "echo", 1024, 1024)}
        )
            .registerPlugin();
    ASSERT_TRUE(rejected.transportSucceeded) << rejected.message;
    EXPECT_FALSE(rejected.accepted);
    EXPECT_FALSE(rejected.message.empty());
    // 续租属于已完成握手的原客户端，不能仅凭相同进程 UUID 构造另一个客户端续租。
    const auto heartbeat = transport.heartbeat();
    EXPECT_TRUE(heartbeat.transportSucceeded);
    EXPECT_TRUE(heartbeat.accepted);

    dcp::test::HttpClient http("127.0.0.1", options.httpPort);
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    bool discovered = false;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto response = http.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/test.registration");
        if (response.response && response.response->statusCode == 200) {
            const auto plugin = Json::parse(response.response->body);
            EXPECT_EQ(plugin.at("display_name"), definition.displayName);
            ASSERT_EQ(plugin.at("releases").size(), 1U);
            EXPECT_FALSE(plugin.at("releases")[0].contains("package_digest"));
            discovered = true;
            break;
        }
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_TRUE(discovered);
    const auto stoppedAt = std::chrono::steady_clock::now();
    EXPECT_TRUE(app.Stop());
    EXPECT_LT(std::chrono::steady_clock::now() - stoppedAt, 500ms);
    EXPECT_FALSE(app.IsRunning());
    EXPECT_TRUE(app.InstanceId().empty());
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_NE(app.InstanceId(), platformInstance);
    EXPECT_TRUE(app.Stop());
}

TEST_F(PlatformAppTest, CombinedRecoversExpiredLocalRegistrationWithoutChangingProcessIdentity)
{
    auto options = Options();
    options.registration.heartbeatInterval = 500ms;
    options.nodes.heartbeatTimeout = 2s;
    options.nodes.expirySweepInterval = 1ms;
    std::atomic<std::int64_t> clockOffset{0};
    options.nodes.clockNow = [&] {
        return std::chrono::steady_clock::now() + std::chrono::milliseconds(clockOffset.load());
    };
    PlatformApp app(options);
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto instance = app.InstanceId();
    std::this_thread::sleep_for(20ms);
    clockOffset = 10000;
    const auto expiryDeadline = std::chrono::steady_clock::now() + 50ms;
    while (app.IsNodeRegistered(options.rpcEndpoint) && std::chrono::steady_clock::now() < expiryDeadline) {
        std::this_thread::sleep_for(1ms);
    }
    ASSERT_FALSE(app.IsNodeRegistered(options.rpcEndpoint));
    // 时钟跳跃只制造一次失租；随后的新登记采用同一进程UUID，不重放业务。
    const auto deadline = std::chrono::steady_clock::now() + 2s;
    bool recovered = false;
    while (std::chrono::steady_clock::now() < deadline) {
        if (app.IsNodeRegistered(options.rpcEndpoint)) {
            recovered = true;
            break;
        }
        std::this_thread::sleep_for(1ms);
    }
    EXPECT_TRUE(recovered);
    EXPECT_EQ(app.InstanceId(), instance);
    EXPECT_EQ(app.LocalDispatchCount(), 0U);
    Exercise(app, options, options.rpcEndpoint);
    EXPECT_EQ(app.LocalDispatchCount(), 1U);
    EXPECT_TRUE(app.Stop());
}

TEST_F(PlatformAppTest, ControlAndExecutionUseSameAppAndRemoteDispatch)
{
    const auto controlOptions = Options(PlatformRole::kControl);
    auto executionOptions = Options(PlatformRole::kExecution);
    executionOptions.controlEndpoint = controlOptions.rpcEndpoint;
    PlatformApp control(controlOptions);
    PlatformApp execution(executionOptions);
    std::string error;
    ASSERT_TRUE(control.Start(error)) << error;
    ASSERT_TRUE(execution.Start(error)) << error;
    Exercise(control, controlOptions, executionOptions.rpcEndpoint);
    EXPECT_EQ(control.LocalDispatchCount(), 0U);
    execution.Stop();
    control.Stop();
}

TEST_F(PlatformAppTest, CloseRejectsStartUntilStopDrainsAndChangesIdentity)
{
    PlatformApp app(Options());
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto first = app.InstanceId();
    app.Close();
    app.Close();
    EXPECT_FALSE(app.IsRunning());
    EXPECT_FALSE(app.Start(error));
    EXPECT_FALSE(error.empty());
    EXPECT_EQ(app.InstanceId(), first);
    app.Stop();
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_TRUE(app.IsRunning());
    EXPECT_NE(app.InstanceId(), first);
    app.Stop();
}

TEST_F(PlatformAppTest, OccupiedRpcPortRollsBackAndCanRestart)
{
    const auto options = Options();
    brpc::Server occupied;
    ASSERT_EQ(occupied.Start(options.rpcEndpoint.c_str(), nullptr), 0);
    PlatformApp app(options);
    std::string error;
    EXPECT_FALSE(app.Start(error));
    EXPECT_FALSE(error.empty());
    EXPECT_FALSE(app.IsRunning());
    occupied.Stop(0);
    occupied.Join();
    ASSERT_TRUE(app.Start(error)) << error;
    app.Stop();
}

TEST_F(PlatformAppTest, EveryRoleRollsBackAtEachStartupBoundaryAndReusesItsPorts)
{
    const std::vector<PlatformStartStage> stages{PlatformStartStage::kBindings,    PlatformStartStage::kPluginDirectory,
                                                 PlatformStartStage::kTaskService, PlatformStartStage::kControl,
                                                 PlatformStartStage::kRpc,         PlatformStartStage::kRegistration,
                                                 PlatformStartStage::kHttp,        PlatformStartStage::kReady};
    for (const auto role : {PlatformRole::kCombined, PlatformRole::kControl, PlatformRole::kExecution}) {
        SCOPED_TRACE(static_cast<int>(role));
        std::unique_ptr<PlatformApp> remoteControl;
        auto controlOptions = Options(PlatformRole::kControl);
        if (role == PlatformRole::kExecution) {
            controlOptions.projection.dbPath = m_directory / "remote-control.db";
            remoteControl = std::make_unique<PlatformApp>(controlOptions);
            std::string error;
            ASSERT_TRUE(remoteControl->Start(error)) << error;
        }
        for (const auto failedStage : stages) {
            if (!HasExecution(role) && (failedStage == PlatformStartStage::kPluginDirectory ||
                                        failedStage == PlatformStartStage::kTaskService)) {
                continue;
            }
            SCOPED_TRACE(static_cast<int>(failedStage));
            auto options = Options(role);
            if (role == PlatformRole::kExecution) {
                options.controlEndpoint = controlOptions.rpcEndpoint;
            }
            bool injected = false;
            options.failStartStage = [failedStage, &injected](PlatformStartStage stage) {
                if (stage == failedStage && !injected) {
                    injected = true;
                    return true;
                }
                return false;
            };
            PlatformApp app(options);
            std::string error;
            EXPECT_FALSE(app.Start(error));
            EXPECT_TRUE(injected);
            EXPECT_FALSE(error.empty());
            EXPECT_FALSE(app.IsRunning());
            EXPECT_TRUE(app.InstanceId().empty());
            EXPECT_TRUE(app.Stop());
            ASSERT_TRUE(app.Start(error)) << error;
            EXPECT_TRUE(app.IsRunning());
            const auto instance = app.InstanceId();
            EXPECT_FALSE(instance.empty());
            if (HasControl(role)) {
                dcp::test::HttpClient http("127.0.0.1", options.httpPort);
                const auto status = http.Request(brpc::HTTP_METHOD_GET, "/status");
                ASSERT_TRUE(status.response) << status.transportError;
                EXPECT_EQ(status.response->statusCode, 200);
            } else {
                EXPECT_TRUE(remoteControl->IsNodeRegistered(options.rpcEndpoint));
            }
            EXPECT_TRUE(app.Stop());
            EXPECT_TRUE(app.InstanceId().empty());
            ASSERT_TRUE(app.Start(error)) << error;
            EXPECT_NE(app.InstanceId(), instance);
            EXPECT_TRUE(app.Stop());
        }
        if (remoteControl) {
            EXPECT_TRUE(remoteControl->Stop());
        }
    }
}

TEST_F(PlatformAppTest, SynchronousResultsDoNotRequirePersistentResultDirectory)
{
    std::filesystem::create_directories(m_directory / "data");
    struct RestoreDirectory
    {
        std::filesystem::path original = std::filesystem::current_path();
        ~RestoreDirectory()
        {
            std::error_code ignored;
            std::filesystem::current_path(original, ignored);
        }
    } restoreDirectory;
    std::filesystem::current_path(m_directory);
    const auto resultPath = m_directory / "data/results";
    const auto options = Options();
    PlatformApp app(options);
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    Exercise(app, options, options.rpcEndpoint);
    EXPECT_TRUE(app.Stop());
    EXPECT_FALSE(std::filesystem::exists(resultPath));

    // 旧结果路径即使被普通文件占用，也不能阻断启动、计算或完整 HTTP 返回。
    std::ofstream(resultPath) << "保留旧结果，不再访问";
    ASSERT_TRUE(std::filesystem::is_regular_file(resultPath));
    ASSERT_TRUE(app.Start(error)) << error;
    Exercise(app, options, options.rpcEndpoint);
    EXPECT_TRUE(app.Stop());
    EXPECT_TRUE(std::filesystem::is_regular_file(resultPath));
}

TEST_F(PlatformAppTest, FailedCapabilityConstructionReleasesPartialResourcesBeforeRestart)
{
    const auto options = Options();
    std::filesystem::create_directories(m_directory);
    {
        // 投影已初始化，输入缓存因路径被普通文件占用而构造失败。
        std::ofstream blocker(options.payloadDirectory);
        ASSERT_TRUE(blocker);
        blocker << "阻断输入缓存目录建立";
    }
    PlatformApp app(options);
    std::string error;
    EXPECT_FALSE(app.Start(error));
    EXPECT_FALSE(error.empty());
    EXPECT_TRUE(app.InstanceId().empty());
    EXPECT_TRUE(app.Stop());
    ASSERT_TRUE(std::filesystem::remove(options.payloadDirectory));
    // 同一投影和端口能够重新建立，证明失败的能力构造没有留下活跃 owner 或监听。
    ASSERT_TRUE(app.Start(error)) << error;
    EXPECT_TRUE(app.IsNodeRegistered(options.rpcEndpoint));
    dcp::test::HttpClient http("127.0.0.1", options.httpPort);
    const auto status = http.Request(brpc::HTTP_METHOD_GET, "/status");
    ASSERT_TRUE(status.response) << status.transportError;
    EXPECT_EQ(status.response->statusCode, 200);
    EXPECT_TRUE(app.Stop());
}

TEST_F(PlatformAppTest, RejectsExecutionPointingToItselfAndInsufficientRpcThreads)
{
    auto options = Options(PlatformRole::kExecution);
    options.controlEndpoint = options.rpcEndpoint;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
    options = Options();
    options.rpcThreads = 1;
    EXPECT_THROW(ValidatePlatformOptions(options), std::invalid_argument);
}

TEST_F(PlatformAppTest, ConcurrentStopsWaitForOldGenerationWhileRestartKeepsNewInstance)
{
    auto options = Options();
    std::promise<void> draining;
    std::promise<void> release;
    auto released = release.get_future().share();
    options.beforeStopDrain = [&draining, released] {
        draining.set_value();
        released.wait();
    };
    PlatformApp app(options);
    std::string error;
    ASSERT_TRUE(app.Start(error)) << error;
    const auto firstId = app.InstanceId();
    auto firstStop = std::async(std::launch::async, [&app] { app.Stop(); });
    const auto entered = draining.get_future().wait_for(2s);
    if (entered != std::future_status::ready) {
        release.set_value();
    }
    ASSERT_EQ(entered, std::future_status::ready);
    auto secondStop = std::async(std::launch::async, [&app] { app.Stop(); });
    const auto stopWaiting = secondStop.wait_for(40ms);
    auto restart = std::async(std::launch::async, [&app] {
        std::string failure;
        return app.Start(failure);
    });
    const auto startWaiting = restart.wait_for(40ms);
    release.set_value();
    firstStop.get();
    secondStop.get();
    EXPECT_EQ(stopWaiting, std::future_status::timeout);
    EXPECT_EQ(startWaiting, std::future_status::timeout);
    EXPECT_TRUE(restart.get());
    EXPECT_TRUE(app.IsRunning());
    EXPECT_NE(app.InstanceId(), firstId);
    // 观察点第二次触发的 promise 已交付，App 隔离其异常后仍须完整排空。
    app.Stop();
}

TEST_F(PlatformAppTest, ReadsDeploymentConfigurationAndUsesCodePolicies)
{
    std::filesystem::create_directories(m_directory);
    const auto path = m_directory / "platform.yaml";
    {
        std::ofstream output(path);
        output << "platform:\n  role: execution\n  rpc_endpoint: 127.0.0.1:8720\n"
                  "  resources:\n    memory_max_bytes: 2147483648\n    managed_memory_bytes: 1073741824\n"
                  "  control_endpoint: 127.0.0.1:8721\n";
    }
    const auto options = LoadPlatformOptions(path);
    EXPECT_EQ(options.role, PlatformRole::kExecution);
    EXPECT_EQ(options.controlEndpoint, "127.0.0.1:8721");
    EXPECT_EQ(options.maxLiveSessions, 64U);
    EXPECT_EQ(options.dispatch.maxResultSize, 256U * 1024 * 1024);
    EXPECT_EQ(options.projection.mode, "platform");
    {
        std::ofstream output(path);
        output << "platform:\n  role: combined\n"
                  "  resources:\n    memory_max_bytes: 2147483648\n    managed_memory_bytes: 1073741824\n"
                  "worker:\n  endpoint: 127.0.0.1:9999\n";
    }
    const auto defaults = LoadPlatformOptions(path);
    EXPECT_EQ(defaults.role, PlatformRole::kCombined);
    EXPECT_EQ(defaults.rpcEndpoint, "127.0.0.1:8720");
}

}  // namespace
}  // namespace dcp

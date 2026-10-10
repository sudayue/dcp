/** @file ModelProcessTest.cpp
 * @brief 正式 Model 子进程的 v3 执行、实际实例和停止行为。
 */
#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <optional>
#include <spawn.h>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <httplib.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include "application/PlatformApp.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "job/NodeExecutionClient.h"
#include "node/NodeControlRpc.h"
#include "node/NodeProbeClient.h"
#include "node/NodeService.h"
#include "plugin_runtime_v5.pb.h"
#include "plugins/model/ModelPackage.h"
#include "projection/RuntimeDb.h"
#include "support/PortUtils.h"
#include "transport/ExecutionV5Codec.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::ExecutionCode;
using execution_contract::ExecutionInvocation;
using execution_contract::ExecutionOutcome;

class ModelProcess
{
public:
    ~ModelProcess() { Stop(); }

    bool Start(std::vector<std::string> arguments)
    {
        if (m_processId > 0 || arguments.empty()) {
            return false;
        }
        std::vector<char*> argv;
        for (auto& argument : arguments) {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);
        return posix_spawn(&m_processId, argv.front(), nullptr, nullptr, argv.data(), environ) == 0;
    }

    std::optional<int> Wait(std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (m_processId > 0) {
            int status = 0;
            const auto result = waitpid(m_processId, &status, WNOHANG);
            if (result == m_processId) {
                m_processId = -1;
                return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            }
            if (result < 0 && errno != EINTR) {
                m_processId = -1;
                return -1;
            }
            if (std::chrono::steady_clock::now() >= deadline) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return std::nullopt;
    }

    void SignalStop()
    {
        if (m_processId > 0) {
            EXPECT_EQ(kill(m_processId, SIGTERM), 0);
        }
    }

    void Stop()
    {
        SignalStop();
        if (m_processId > 0 && !Wait(std::chrono::seconds(3))) {
            kill(m_processId, SIGKILL);
            while (waitpid(m_processId, nullptr, 0) < 0 && errno == EINTR) {
            }
            m_processId = -1;
        }
    }

private:
    pid_t m_processId = -1;
};

// 成员按组件依赖及逆序析构排列；brpc::Server 的对齐填充不优先于借用生命周期。
// NOLINTNEXTLINE(clang-analyzer-optin.performance.Padding)
class ModelWorker
{
public:
    ModelWorker()
        : m_instanceId(GenerateUuidV4())
        , m_directory(PluginDirectoryOptions{std::chrono::milliseconds(100), {}})
        , m_plugins(
              PluginServiceOptions{std::chrono::milliseconds(10), {}, {}, {}}, m_directory,
              [this](
                  node_execution::PluginTarget target, ExecutionInvocation invocation,
                  node_execution::TimePoint deadline, execution_contract::ExecutionDone done
              ) { m_client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done)); }
          )
        , m_registration(m_plugins, [this](const std::string& endpoint) { return m_client.Probe(endpoint); })
        , m_tasks(NodeExecutionOptions{2}, m_plugins)
        , m_execution(m_tasks, m_instanceId)
    {
    }

    ~ModelWorker()
    {
        m_execution.SetReady(false);
        m_tasks.Close();
        m_server.Stop(0);
        m_tasks.Stop();
        m_server.Join();
        m_plugins.Stop();
    }

    bool Start()
    {
        if (!m_plugins.Start() || !m_tasks.Start() ||
            m_server.AddService(&m_registration, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            m_server.AddService(&m_execution, brpc::SERVER_DOESNT_OWN_SERVICE) != 0 ||
            m_server.Start("127.0.0.1:0", nullptr) != 0) {
            return false;
        }
        brpc::ChannelOptions options;
        options.timeout_ms = 1000;
        options.max_retry = 0;
        if (m_channel.Init(Endpoint().c_str(), &options) != 0) {
            return false;
        }
        m_execution.SetReady(true);
        return true;
    }

    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    std::size_t PluginCount() const { return m_directory.Count(); }
    bool WaitForPlugin() const
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            if (PluginCount() == 1) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return false;
    }

    ExecutionOutcome Execute(const ExecutionInvocation& invocation)
    {
        execution::v5::ExecuteRequest request;
        auto pinned = invocation;
        const auto projection = m_directory.Capture();
        if (!projection.plugins.empty()) {
            pinned.expectedPluginInstanceId = projection.plugins.front().instanceId;
        }
        protocol::v5::WriteInvocation(std::move(pinned), m_instanceId, &request);
        execution::v5::ExecuteResponse response;
        brpc::Controller controller;
        node::v5::NodeExecutionService_Stub stub(&m_channel);
        stub.Execute(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return protocol::v5::ReadOutcome(
            std::move(response), invocation.request.requestId, execution_contract::MakePluginSelection(invocation),
            {"model.json", 1}, invocation.maxResultBytes
        );
    }

private:
    std::string m_instanceId;
    PluginDirectory m_directory;
    PluginClient m_client;
    PluginService m_plugins;
    PluginRegistrationRpc m_registration;
    NodeExecutionService m_tasks;
    NodeExecutionRpc m_execution;
    brpc::Server m_server;
    brpc::Channel m_channel;
};

class ModelMaster
{
public:
    explicit ModelMaster(const std::filesystem::path& database)
        : m_database(RuntimeDbOptions{database.string(), "master"})
        , m_workers({})
        , m_rpc(m_workers, [this](const std::string& endpoint) { return m_probe.Probe(endpoint); })
    {
    }
    ~ModelMaster()
    {
        m_server.Stop(0);
        m_server.Join();
        m_workers.Stop();
        m_database.Close();
    }
    bool Start()
    {
        return m_database.Initialize(getpid()) == RuntimeDbInitResult::kReady && m_workers.Start() &&
               m_server.AddService(&m_rpc, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    bool WaitForPlugin() const
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            if (!m_workers.ListPluginDescriptors().empty()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    void CloseProjection() { m_database.Close(); }
    ExecutionOutcome Execute(ExecutionInvocation invocation)
    {
        auto reserved = m_workers.ReserveNode(
            execution_contract::MakePluginSelection(invocation), invocation.request.input.ByteSize(),
            invocation.maxResultBytes
        );
        if (const auto* failure = std::get_if<ReserveFailure>(&reserved)) {
            // 完成通知可能早于通信尾部释放预留；容量拒绝仍是 Unavailable，不能冒充合同缺失。
            if (*failure == ReserveFailure::kUnavailable) {
                return ExecutionOutcome::Failed(ExecutionCode::kUnavailable, "测试 Master 调度容量仍被占用");
            }
            return ExecutionOutcome::Failed(ExecutionCode::kNotFound, "测试 Master 没有满足合同的 Worker");
        }
        auto reservation = std::make_shared<NodeReservation>(std::get<NodeReservation>(std::move(reserved)));
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto future = promise->get_future();
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(invocation.remainingTimeoutMs);
        m_client.ExecuteAsync(
            reservation->Target(), std::move(invocation), deadline,
            [promise, reservation](ExecutionOutcome outcome) { promise->set_value(std::move(outcome)); }
        );
        if (future.wait_for(std::chrono::seconds(3)) != std::future_status::ready) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "测试 Master 未收到执行完成");
        }
        return future.get();
    }

private:
    RuntimeDb m_database;
    NodeService m_workers;
    NodeProbeClient m_probe;
    NodeControlRpc m_rpc;
    NodeExecutionClient m_client;
    brpc::Server m_server;
};

class ModelProcessTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_root = std::filesystem::temp_directory_path() / ("dcp-model-v3-" + GenerateUuidV4());
        m_package = m_root / "model";
        m_database = m_root / "plugin.db";
        std::filesystem::create_directories(m_package / "lib");
        std::filesystem::copy_file(DCP_TEST_ALGO_SO_PATH, m_package / "lib/libtest_algo.so");
        const auto port = test::AllocateAvailablePort();
        ASSERT_GT(port, 0);
        m_endpoint = "127.0.0.1:" + std::to_string(port);
        brpc::ChannelOptions options;
        options.timeout_ms = 100;
        options.max_retry = 0;
        ASSERT_EQ(m_channel.Init(m_endpoint.c_str(), &options), 0);
    }

    void TearDown() override
    {
        m_process.Stop();
        std::error_code error;
        std::filesystem::remove_all(m_root, error);
        EXPECT_FALSE(error) << error.message();
    }

    void Register(const std::string& function, const std::string& abi, std::size_t resultBytes = 1024)
    {
        std::ofstream metadata(m_package / "model_info.json");
        metadata << nlohmann::json{
            {"name", "进程测试模型"},
            {"model_version", "V1.5"},
            {"dynamic_link_lib_name", "libtest_algo.so"},
            {"calc_function_name", function},
            {"calc_func_signature", abi},
            {"max_result_bytes", resultBytes}
        }.dump();
        metadata.close();
        std::string error;
        const auto package = ModelPackage::Read(m_package, error);
        ASSERT_TRUE(package) << error;
        if (!package) {
            return;
        }
        sqlite3* rawDatabase = nullptr;
        ASSERT_EQ(sqlite3_open(m_database.c_str(), &rawDatabase), SQLITE_OK);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(rawDatabase, &sqlite3_close);
        std::ifstream schemaFile(DCP_PLUGIN_SCHEMA_PATH);
        ASSERT_TRUE(schemaFile);
        const std::string schema((std::istreambuf_iterator<char>(schemaFile)), std::istreambuf_iterator<char>());
        ASSERT_EQ(sqlite3_exec(database.get(), schema.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
        ASSERT_EQ(
            sqlite3_exec(
                database.get(), "INSERT INTO plugin VALUES('test.model','进程测试','external','model',1);", nullptr,
                nullptr, nullptr
            ),
            SQLITE_OK
        );
        const auto sql = "INSERT INTO plugin_release VALUES('test.model','release.2','" + package->packageDigest +
                         "','进程测试模型','1.5',1);";
        ASSERT_EQ(sqlite3_exec(database.get(), sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
    }

    void Start(const std::vector<std::string>& extra = {})
    {
        std::vector<std::string> arguments{
            DCP_MODEL_PATH,
            "--model_dir=" + m_package.string(),
            "--plugin_db=" + m_database.string(),
            "--listen_endpoint=" + m_endpoint,
            "--advertise_endpoint=" + m_endpoint,
            "--log_file=" + (m_root / "model.log").string()
        };
        arguments.insert(arguments.end(), extra.begin(), extra.end());
        ASSERT_TRUE(m_process.Start(std::move(arguments)));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            v5::ProbeRequest request;
            request.set_protocol_version(protocol::v5::kExecutionProtocolVersion);
            v5::ProbeResponse response;
            brpc::Controller controller;
            v5::PluginRuntimeService_Stub stub(&m_channel);
            stub.Probe(&controller, &request, &response, nullptr);
            if (!controller.Failed() && response.protocol_version() == protocol::v5::kExecutionProtocolVersion) {
                std::string error;
                const auto descriptor = protocol::v5::ReadDescriptor(response.plugin().definition(), error);
                ASSERT_TRUE(descriptor) << error;
                if (descriptor) {
                    m_descriptor = *descriptor;
                }
                m_instanceId = response.instance_id();
                m_maxLiveSessions = response.plugin().max_live_sessions();
                ASSERT_TRUE(IsValidUuid(m_instanceId));
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        FAIL() << "Model 进程未在限定时间内提供 v3 服务";
    }

    void CheckHttpAbi(const std::string& function, const std::string& abi, bool expectedFailure = false)
    {
        ASSERT_NO_FATAL_FAILURE(Register(function, abi));
        PlatformOptions masterOptions;
        masterOptions.role = PlatformRole::kControl;
        masterOptions.httpPort = test::AllocateAvailablePort();
        masterOptions.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        masterOptions.projection.dbPath = m_root / "http-runtime.db";
        masterOptions.results.directory = m_root / "results";
        masterOptions.results.minFreeBytes = 0;
        masterOptions.jobs.resultRetention = std::chrono::seconds(1);
        PlatformApp master(masterOptions);
        ASSERT_TRUE(master.Start());
        PlatformOptions workerOptions;
        workerOptions.role = PlatformRole::kExecution;
        workerOptions.controlEndpoint = masterOptions.rpcEndpoint;
        workerOptions.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        workerOptions.registration.heartbeatInterval = std::chrono::milliseconds(20);
        PlatformApp worker(workerOptions);
        ASSERT_TRUE(worker.Start());
        ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + workerOptions.rpcEndpoint, "--heartbeat_interval_ms=20"}
        ));
        httplib::Client client("127.0.0.1", masterOptions.httpPort);
        client.set_read_timeout(3, 0);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool discovered = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = client.Get("/api/dcp/v3/plugins/test.model");
            if (response && response->status == 200) {
                const auto release = nlohmann::json::parse(response->body).at("releases").at(0);
                EXPECT_EQ(release.at("source"), "external");
                EXPECT_EQ(release.at("adapter"), "model");
                EXPECT_EQ(release.at("package_digest"), m_descriptor.packageDigest);
                discovered = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ASSERT_TRUE(discovered);
        const httplib::Headers headers{
            {"DCP-Plugin-Version", m_descriptor.version},
            {"DCP-Package-Digest", m_descriptor.packageDigest},
            {"DCP-Operation", "model.invoke"},
            {"DCP-Input-Schema", "model.json"},
            {"DCP-Input-Schema-Version", "1"},
            {"DCP-Request-Id", "model-http-request"},
            {"DCP-Timeout-Ms", "2000"},
            {"DCP-Max-Result-Bytes", "1024"}
        };
        const auto submitted =
            client.Post("/api/dcp/v3/plugins/test.model/jobs", headers, R"({"value":47})", "application/json");
        ASSERT_TRUE(submitted);
        ASSERT_EQ(submitted->status, 202) << submitted->body;
        const auto admitted = nlohmann::json::parse(submitted->body);
        std::optional<nlohmann::json> terminal;
        const auto finishDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < finishDeadline) {
            const auto response = client.Get(admitted.at("status_url").get<std::string>());
            if (response && response->status == 200) {
                auto status = nlohmann::json::parse(response->body);
                if (status.at("state") == "succeeded" || status.at("state") == "failed") {
                    terminal = std::move(status);
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ASSERT_TRUE(terminal);
        if (!terminal) {
            return;
        }
        const auto result = client.Get(admitted.at("result_url").get<std::string>());
        ASSERT_TRUE(result);
        if (expectedFailure) {
            EXPECT_EQ(terminal->at("state"), "failed");
            EXPECT_EQ(terminal->at("error").at("external_code"), 17);
            EXPECT_EQ(terminal->at("error").at("diagnostics"), R"({"diagnostic":"test"})");
            EXPECT_EQ(result->status, 409);
            EXPECT_FALSE(terminal->contains("result_bytes"));
        } else {
            EXPECT_EQ(terminal->at("state"), "succeeded");
            EXPECT_EQ(terminal->at("execution_receipt").at("plugin_instance_id"), m_instanceId);
            EXPECT_EQ(result->status, 200);
            EXPECT_EQ(result->body, R"({"echo":{"value":47}})");
            EXPECT_EQ(result->get_header_value("DCP-Plugin-Instance-Id"), m_instanceId);
            EXPECT_EQ(result->get_header_value("Content-Type"), "application/json");
            EXPECT_FALSE(terminal->contains("result"));
        }
        m_process.SignalStop();
        EXPECT_EQ(m_process.Wait(std::chrono::seconds(3)), 0);
        worker.Stop();
        master.Stop();
    }

    ExecutionInvocation Invocation(std::string input) const
    {
        ExecutionInvocation invocation;
        invocation.target = {m_descriptor.pluginId, m_descriptor.version, m_descriptor.packageDigest};
        invocation.request = {
            GenerateUuidV4(),
            "model.invoke",
            {"model.json", 1, execution_contract::PayloadEncoding::kJson, std::move(input)}
        };
        invocation.remainingTimeoutMs = 1000;
        invocation.maxResultBytes = m_descriptor.limits.maxResultBytes;
        return invocation;
    }

    ExecutionOutcome Execute(const ExecutionInvocation& invocation, const std::string& instanceId)
    {
        execution::v5::ExecuteRequest request;
        protocol::v5::WriteInvocation(invocation, instanceId, &request);
        execution::v5::ExecuteResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(1500);
        v5::PluginRuntimeService_Stub stub(&m_channel);
        stub.Execute(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return protocol::v5::ReadOutcome(
            std::move(response), invocation.request.requestId, execution_contract::MakePluginSelection(invocation),
            {"model.json", 1}, invocation.maxResultBytes
        );
    }

    std::filesystem::path m_root;
    std::filesystem::path m_package;
    std::filesystem::path m_database;
    std::string m_endpoint;
    std::string m_instanceId;
    std::size_t m_maxLiveSessions = 0;
    PluginDescriptor m_descriptor;
    brpc::Channel m_channel;
    ModelProcess m_process;
};

TEST_F(ModelProcessTest, StringRefExecutesThroughFormalBinaryWithExactReleaseReceipt)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    ASSERT_NO_FATAL_FAILURE(Start());
    EXPECT_EQ(m_descriptor.pluginId, "test.model");
    EXPECT_EQ(m_descriptor.version, "release.2");
    EXPECT_EQ(m_descriptor.source, PluginSource::kExternal);
    EXPECT_EQ(m_descriptor.adapter, "model");
    const auto result = Execute(Invocation(R"({"value":7})"), m_instanceId);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.InlineData(), R"({"echo":{"value":7}})");
    const auto& receipt = std::get<ExecutionSuccess>(result.value).receipt;
    ASSERT_TRUE(receipt);
    if (receipt) {
        EXPECT_EQ(receipt->pluginInstanceId, m_instanceId);
        EXPECT_EQ(receipt->target.packageDigest, m_descriptor.packageDigest);
    }
}

TEST_F(ModelProcessTest, CstrExecutesThroughFormalBinary)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestCstr", "cstr"));
    ASSERT_NO_FATAL_FAILURE(Start({"--max_queued=0"}));
    EXPECT_EQ(m_descriptor.limits.maxQueued, 64U);
    EXPECT_EQ(m_maxLiveSessions, 1U);
    EXPECT_EQ(
        std::get<ExecutionSuccess>(Execute(Invocation("{}"), m_instanceId).value).result.InlineData(), R"({"echo":{}})"
    );
}

TEST_F(ModelProcessTest, ExternalErrorRetainsCodeAndDiagnosticsOutsideSuccessfulResult)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveErrorCstr", "cstr"));
    ASSERT_NO_FATAL_FAILURE(Start());
    const auto outcome = Execute(Invocation("{}"), m_instanceId);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).externalCode, 17);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).diagnostics, R"({"diagnostic":"test"})");
    EXPECT_FALSE(outcome.IsSucceeded());
}

TEST_F(ModelProcessTest, SuccessfulRestartChangesInstanceAndRejectsOldInstance)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    ASSERT_NO_FATAL_FAILURE(Start());
    const auto originalInstance = m_instanceId;
    m_process.SignalStop();
    EXPECT_EQ(m_process.Wait(std::chrono::seconds(3)), 0);
    ASSERT_NO_FATAL_FAILURE(Start());
    EXPECT_NE(originalInstance, m_instanceId);
    EXPECT_EQ(Execute(Invocation("{}"), originalInstance).Code(), ExecutionCode::kInstanceMismatch);
    auto changed = Invocation("{}");
    changed.target.packageDigest.assign(64, 'a');
    EXPECT_EQ(Execute(changed, m_instanceId).Code(), ExecutionCode::kNotFound);
    EXPECT_TRUE(Execute(Invocation("{}"), m_instanceId).IsSucceeded());
}

TEST_F(ModelProcessTest, CallerTimeoutKeepsActualSlotUntilAlgorithmFinishes)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveSleepStringRef", "string_ref"));
    ASSERT_NO_FATAL_FAILURE(Start({"--max_queued=0", "--execution_timeout_ms=0"}));
    auto slow = Invocation(R"({"sleep_ms":250})");
    slow.remainingTimeoutMs = 30;
    const auto timedOut = Execute(slow, m_instanceId);
    EXPECT_EQ(timedOut.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(timedOut.ExecutionMayContinue());
    EXPECT_EQ(Execute(Invocation(R"({"sleep_ms":1})"), m_instanceId).Code(), ExecutionCode::kUnavailable);
    std::this_thread::sleep_for(std::chrono::milliseconds(260));
    EXPECT_TRUE(Execute(Invocation(R"({"sleep_ms":1})"), m_instanceId).IsSucceeded());
}

TEST_F(ModelProcessTest, ExcessiveResultIsRejectedByRealAdapter)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveLargeStringRef", "string_ref", 16));
    ASSERT_NO_FATAL_FAILURE(Start());
    const auto outcome = Execute(Invocation("{}"), m_instanceId);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_FALSE(outcome.IsSucceeded());
}

TEST_F(ModelProcessTest, FormalStringRefModelRegistersAndExecutesThroughRealWorker)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    ModelWorker worker;
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + worker.Endpoint(), "--heartbeat_interval_ms=20"}));
    ASSERT_TRUE(worker.WaitForPlugin());
    const auto outcome = worker.Execute(Invocation(R"({"value":9})"));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).result.InlineData(), R"({"echo":{"value":9}})");
    const auto& receipt = std::get<ExecutionSuccess>(outcome.value).receipt;
    ASSERT_TRUE(receipt);
    if (receipt) {
        EXPECT_EQ(receipt->pluginInstanceId, m_instanceId);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_EQ(worker.PluginCount(), 1U);
    m_process.SignalStop();
    EXPECT_EQ(m_process.Wait(std::chrono::seconds(3)), 0);
}

TEST_F(ModelProcessTest, FormalCstrModelRetainsExternalDiagnosticAcrossWorkerHop)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveErrorCstr", "cstr"));
    ModelWorker worker;
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + worker.Endpoint()}));
    ASSERT_TRUE(worker.WaitForPlugin());
    const auto outcome = worker.Execute(Invocation("{}"));
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).externalCode, 17);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).diagnostics, R"({"diagnostic":"test"})");
    EXPECT_FALSE(outcome.IsSucceeded());
    m_process.SignalStop();
    EXPECT_EQ(m_process.Wait(std::chrono::seconds(3)), 0);
}

TEST_F(ModelProcessTest, ExactReleaseAndActualPluginReceiptSurviveMasterAndFormalWorker)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    ModelMaster master(m_root / "runtime.db");
    ASSERT_TRUE(master.Start());
    PlatformOptions options;
    options.role = PlatformRole::kExecution;
    options.controlEndpoint = master.Endpoint();
    options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    options.registration.heartbeatInterval = std::chrono::milliseconds(20);
    PlatformApp worker(options);
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + options.rpcEndpoint, "--heartbeat_interval_ms=20"}));
    ASSERT_TRUE(master.WaitForPlugin());
    master.CloseProjection();
    const auto outcome = master.Execute(Invocation(R"({"value":23})"));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).result.InlineData(), R"({"echo":{"value":23}})");
    const auto& receipt = std::get<ExecutionSuccess>(outcome.value).receipt;
    ASSERT_TRUE(receipt);
    if (receipt) {
        EXPECT_EQ(receipt->target.packageDigest, m_descriptor.packageDigest);
        EXPECT_EQ(receipt->target.version, "release.2");
        EXPECT_EQ(receipt->pluginInstanceId, m_instanceId);
    }
    auto different = Invocation("{}");
    different.target.packageDigest.assign(64, 'b');
    EXPECT_EQ(master.Execute(different).Code(), ExecutionCode::kNotFound);
    m_process.Stop();
    worker.Stop();
}

TEST_F(ModelProcessTest, ExternalErrorAndDiagnosticSurviveBothRpcHops)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveErrorCstr", "cstr"));
    ModelMaster master(m_root / "runtime.db");
    ASSERT_TRUE(master.Start());
    PlatformOptions options;
    options.role = PlatformRole::kExecution;
    options.controlEndpoint = master.Endpoint();
    options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    PlatformApp worker(options);
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + options.rpcEndpoint}));
    ASSERT_TRUE(master.WaitForPlugin());
    const auto outcome = master.Execute(Invocation("{}"));
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).externalCode, 17);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).diagnostics, R"({"diagnostic":"test"})");
    EXPECT_FALSE(outcome.IsSucceeded());
    m_process.Stop();
    worker.Stop();
}

TEST_F(ModelProcessTest, MasterTimeoutDoesNotReleasePluginActualRunningSlot)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveSleepStringRef", "string_ref"));
    ModelMaster master(m_root / "runtime.db");
    ASSERT_TRUE(master.Start());
    PlatformOptions options;
    options.role = PlatformRole::kExecution;
    options.controlEndpoint = master.Endpoint();
    options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    PlatformApp worker(options);
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(
        Start({"--platform_endpoint=" + options.rpcEndpoint, "--max_queued=0", "--execution_timeout_ms=0"})
    );
    ASSERT_TRUE(master.WaitForPlugin());
    auto invocation = Invocation(R"({"sleep_ms":250})");
    invocation.remainingTimeoutMs = 40;
    const auto timeout = master.Execute(invocation);
    EXPECT_EQ(timeout.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(timeout.ExecutionMayContinue());
    const auto rejected = master.Execute(Invocation(R"({"sleep_ms":1})"));
    EXPECT_EQ(rejected.Code(), ExecutionCode::kUnavailable);
    std::this_thread::sleep_for(std::chrono::milliseconds(260));
    EXPECT_TRUE(master.Execute(Invocation(R"({"sleep_ms":1})")).IsSucceeded());
    m_process.Stop();
    worker.Stop();
}

TEST_F(ModelProcessTest, StringRefCompletesThroughFormalHttpJobAndDownloadsRawResult)
{
    CheckHttpAbi("SolveTestStringRef", "string_ref");
}
TEST_F(ModelProcessTest, CstrCompletesThroughSameFormalHttpJobContract)
{
    CheckHttpAbi("SolveTestCstr", "cstr");
}
TEST_F(ModelProcessTest, CstrErrorRetainsOriginalCodeAndDiagnosticInHttpJobState)
{
    CheckHttpAbi("SolveErrorCstr", "cstr", true);
}

}  // namespace
}  // namespace dcp::plugin

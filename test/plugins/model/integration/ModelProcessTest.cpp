/** @file ModelProcessTest.cpp
 * @brief 正式 Model 子进程的 v3 执行、实际实例和停止行为。
 */
#include <algorithm>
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
#include "execution/ExecutionControlClient.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginClient.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "job/NodeExecutionClient.h"
#include "job/TaskControlRpc.h"
#include "job/TaskCoordinator.h"
#include "node/NodeControlRpc.h"
#include "node/NodeProbeClient.h"
#include "node/NodeService.h"
#include "plugin_runtime_v6.pb.h"
#include "plugins/framework/PluginDefinition.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "plugins/model/ModelPackage.h"
#include "projection/RuntimeDb.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "support/PortUtils.h"
#include "transport/ExecutionV6Codec.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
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

// 使用正式 combined 装配和 HTTP 接纳，执行绑定由 TaskCoordinator 建立。
class ModelWorker
{
public:
    ModelWorker()
    {
        m_root = std::filesystem::temp_directory_path() / ("dcp-model-worker-" + GenerateUuidV4());
        m_options.role = PlatformRole::kCombined;
        m_options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        m_options.httpPort = test::AllocateAvailablePort();
        m_options.projection.dbPath = m_root / "runtime.db";
        m_options.results.directory = m_root / "results";
        m_options.results.minFreeBytes = 0;
        m_app = std::make_unique<PlatformApp>(m_options);
    }
    ~ModelWorker()
    {
        m_app->Stop();
        std::error_code error;
        std::filesystem::remove_all(m_root, error);
    }
    bool Start() { return m_app->Start(); }
    std::string Endpoint() const { return m_options.rpcEndpoint; }
    std::size_t PluginCount() const
    {
        httplib::Client client("127.0.0.1", m_options.httpPort);
        const auto response = client.Get("/api/dcp/v3/plugins/test.model");
        return response && response->status == 200 ? 1 : 0;
    }
    bool Register(
        const PluginDefinition& definition, const std::string& endpoint, const std::string& instanceId,
        const std::string& instanceName, const PluginCapabilities& capabilities
    ) const
    {
        PluginRegistrationClient client({Endpoint(), 1000});
        return client.RegisterPlugin(definition, endpoint, instanceId, instanceName, capabilities).accepted;
    }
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
    ExecutionOutcome Execute(const BoundExecution& invocation)
    {
        httplib::Client client("127.0.0.1", m_options.httpPort);
        client.set_read_timeout(3, 0);
        const httplib::Headers headers{
            {"DCP-Plugin-Version", invocation.target.version},
            {"DCP-Package-Digest", invocation.target.packageDigest},
            {"DCP-Operation", invocation.request.operation},
            {"DCP-Input-Schema", invocation.request.input.Schema().id},
            {"DCP-Input-Schema-Version", std::to_string(invocation.request.input.Schema().version)},
            {"DCP-Request-Id", invocation.request.requestId},
            {"DCP-Timeout-Ms", std::to_string(invocation.remainingTimeoutMs)},
            {"DCP-Max-Result-Bytes", std::to_string(invocation.maxResultBytes)}
        };
        const auto submitted = client.Post(
            "/api/dcp/v3/plugins/" + invocation.target.pluginId + "/jobs", headers,
            invocation.request.input.InlineData(), "application/json"
        );
        if (!submitted || submitted->status != 202) {
            return ExecutionOutcome::Failed(ExecutionCode::kNotFound, "正式 HTTP 接纳失败");
        }
        const auto admitted = nlohmann::json::parse(submitted->body);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = client.Get(admitted.at("status_url").get<std::string>());
            if (!response || response->status != 200) {
                continue;
            }
            const auto status = nlohmann::json::parse(response->body);
            if (status.at("state") == "succeeded") {
                const auto result = client.Get(admitted.at("result_url").get<std::string>());
                if (!result || result->status != 200) {
                    return ExecutionOutcome::Failed(ExecutionCode::kInternal, "正式结果下载失败");
                }
                return ExecutionOutcome::Succeeded(
                    {"model.json", 1, execution_contract::PayloadEncoding::kJson, result->body}, {},
                    {invocation.target, invocation.request.operation,
                     status.at("execution_receipt").at("plugin_instance_id")}
                );
            }
            if (status.contains("error")) {
                const auto& failure = status.at("error");
                const auto name = failure.at("code").get<std::string>();
                auto code = ExecutionCode::kExecutionFailed;
                if (name == "timeout") {
                    code = ExecutionCode::kTimeout;
                } else if (name == "unavailable") {
                    code = ExecutionCode::kUnavailable;
                } else if (name == "instance_mismatch") {
                    code = ExecutionCode::kInstanceMismatch;
                }
                std::optional<int> externalCode;
                if (failure.contains("external_code")) {
                    externalCode = failure.at("external_code").get<int>();
                }
                return ExecutionOutcome::Failed(
                    code, failure.at("message"), failure.value("diagnostics", ""), externalCode,
                    failure.value("execution_may_continue", false)
                );
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, "正式 Job 完成超时");
    }

private:
    std::filesystem::path m_root;
    PlatformOptions m_options;
    std::unique_ptr<PlatformApp> m_app;
};

class ModelMaster
{
public:
    explicit ModelMaster(const std::filesystem::path& database)
        : m_database(RuntimeDbOptions{database.string(), "master"})
        , m_workers({})
        , m_rpc(m_workers, [this](const std::string& endpoint) { return m_probe.Probe(endpoint); }, m_controlId)
    {
        TaskExecutionPort port;
        port.execute = [this](
                           NodeDispatchTarget target, BoundExecution invocation, TaskTimePoint deadline,
                           execution_contract::ExecutionDone done
                       ) {
            m_client.ExecuteAsync(std::move(target), std::move(invocation), deadline, std::move(done));
        };
        m_tasks = std::make_unique<TaskCoordinator>(m_controlId, m_workers, std::move(port));
        m_tasks->ConfigureLifecycle([](const NodeDispatchTarget& target, const std::string& taskId,
                                       ExecutionCode reason) {
            ExecutionControlClient control(target.endpoint, ExecutionControlDestination::kNode);
            return control.Cancel(taskId, reason, target.nodeInstanceId);
        });
        m_taskRpc = std::make_unique<TaskControlRpc>(*m_tasks, m_controlId, 1024 * 1024);
    }
    ~ModelMaster()
    {
        m_tasks->Close();
        m_server.Stop(0);
        m_server.Join();
        m_workers.Stop();
        m_database.Close();
    }
    bool Start()
    {
        return m_database.Initialize(getpid()) == RuntimeDbInitResult::kReady && m_workers.Start() &&
               m_server.AddService(&m_rpc, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.AddService(m_taskRpc.get(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_server.Start("127.0.0.1:0", nullptr) == 0;
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    bool WaitForPlugin() const
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            if (!m_workers.ListPluginPublications().empty()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    void CloseProjection() { m_database.Close(); }
    ExecutionOutcome Execute(BoundExecution invocation)
    {
        auto call = test::Call(std::move(invocation));
        const auto admission = m_tasks->InspectRoot(call);
        if (const auto* failure = std::get_if<NodeAdmissionFailure>(&admission)) {
            const auto code = *failure == NodeAdmissionFailure::kContractNotFound ? ExecutionCode::kNotFound
                                                                                  : ExecutionCode::kUnavailable;
            return ExecutionOutcome::Failed(code, "测试控制节点没有支持本次合同和预算的实例");
        }
        const auto rootId = GenerateUuidV4();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(call.remainingTimeoutMs);
        if (auto failure = m_tasks->AdmitRoot(rootId, call, deadline)) {
            return std::move(*failure);
        }
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto future = promise->get_future();
        m_tasks->ExecuteRoot(rootId, std::move(call), deadline, [this, promise, rootId](ExecutionOutcome outcome) {
            promise->set_value(std::move(outcome));
            m_tasks->FinishRoot(rootId);
        });
        if (future.wait_for(std::chrono::seconds(3)) != std::future_status::ready) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "测试 Master 未收到执行完成");
        }
        return future.get();
    }

private:
    RuntimeDb m_database;
    const std::string m_controlId = GenerateUuidV4();
    NodeService m_workers;
    NodeProbeClient m_probe;
    NodeControlRpc m_rpc;
    NodeExecutionClient m_client;
    std::unique_ptr<TaskCoordinator> m_tasks;
    std::unique_ptr<TaskControlRpc> m_taskRpc;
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
        m_ownedWorker.reset();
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
        const bool hasPlatform = std::any_of(extra.begin(), extra.end(), [](const std::string& option) {
            return option.rfind("--platform_endpoint=", 0) == 0;
        });
        if (!hasPlatform) {
            if (!m_ownedWorker) {
                m_ownedWorker = std::make_unique<ModelWorker>();
                ASSERT_TRUE(m_ownedWorker->Start());
            }
            arguments.push_back("--platform_endpoint=" + m_ownedWorker->Endpoint());
            arguments.push_back("--heartbeat_interval_ms=20");
        }
        arguments.insert(arguments.end(), extra.begin(), extra.end());
        ASSERT_TRUE(m_process.Start(std::move(arguments)));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        std::string probeDiagnostic;
        while (std::chrono::steady_clock::now() < deadline) {
            v6::ProbeRequest request;
            request.set_protocol_version(protocol::v6::kExecutionProtocolVersion);
            v6::ProbeResponse response;
            brpc::Controller controller;
            v6::PluginRuntimeService_Stub stub(&m_channel);
            stub.Probe(&controller, &request, &response, nullptr);
            probeDiagnostic = controller.Failed() ? controller.ErrorText()
                                                  : "protocol_version=" + std::to_string(response.protocol_version());
            if (!controller.Failed() && response.protocol_version() == protocol::v6::kExecutionProtocolVersion) {
                std::string error;
                const auto descriptor = protocol::v6::ReadPublication(response.plugin().definition(), error);
                ASSERT_TRUE(descriptor) << error;
                if (descriptor) {
                    m_descriptor = {
                        descriptor->release, descriptor->metadata, descriptor->operations, descriptor->limits
                    };
                }
                m_instanceId = response.instance_id();
                m_maxLiveSessions = response.plugin().max_live_sessions();
                ASSERT_TRUE(IsValidUuid(m_instanceId));
                if (m_ownedWorker) {
                    const auto advertisement = protocol::v6::ReadAdvertisement(response.plugin(), error);
                    ASSERT_TRUE(advertisement) << error;
                    ASSERT_TRUE(m_ownedWorker->Register(
                        m_descriptor, m_endpoint, m_instanceId, response.instance_name(),
                        {advertisement->enabledOperations, advertisement->maxLiveSessions}
                    ));
                    ASSERT_TRUE(m_ownedWorker->WaitForPlugin());
                }
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        FAIL() << "Model 进程未在限定时间内提供 v6 服务：" << probeDiagnostic;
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
                EXPECT_EQ(release.at("package_digest"), m_descriptor.release.packageDigest);
                discovered = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ASSERT_TRUE(discovered);
        const httplib::Headers headers{
            {"DCP-Plugin-Version", m_descriptor.release.version},
            {"DCP-Package-Digest", m_descriptor.release.packageDigest},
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

    BoundExecution Invocation(std::string input) const
    {
        BoundExecution invocation;
        invocation.target = {
            m_descriptor.release.pluginId, m_descriptor.release.version, m_descriptor.release.packageDigest
        };
        invocation.request = {
            GenerateUuidV4(),
            "model.invoke",
            {"model.json", 1, execution_contract::PayloadEncoding::kJson, std::move(input)}
        };
        invocation.remainingTimeoutMs = 1000;
        invocation.maxResultBytes = m_descriptor.limits.maxResultBytes;
        return invocation;
    }

    ExecutionOutcome Execute(const BoundExecution& invocation, const std::string& instanceId)
    {
        if (m_ownedWorker && instanceId == m_instanceId) {
            return m_ownedWorker->Execute(invocation);
        }
        execution::v6::ExecuteRequest request;
        auto stale = test::CloneInvocation(invocation);
        const auto root = GenerateUuidV4();
        stale.binding = {root, root, GenerateUuidV4(), GenerateUuidV4(), instanceId};
        protocol::v6::WriteInvocation(std::move(stale), instanceId, &request);
        execution::v6::ExecuteResponse response;
        brpc::Controller controller;
        controller.set_timeout_ms(1500);
        v6::PluginRuntimeService_Stub stub(&m_channel);
        stub.Execute(&controller, &request, &response, nullptr);
        EXPECT_FALSE(controller.Failed()) << controller.ErrorText();
        return protocol::v6::ReadOutcome(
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
    PluginDefinition m_descriptor;
    brpc::Channel m_channel;
    std::unique_ptr<ModelWorker> m_ownedWorker;
    ModelProcess m_process;
};

TEST_F(ModelProcessTest, StringRefExecutesThroughFormalBinaryWithExactReleaseReceipt)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    ASSERT_NO_FATAL_FAILURE(Start());
    EXPECT_EQ(m_descriptor.release.pluginId, "test.model");
    EXPECT_EQ(m_descriptor.release.version, "release.2");
    EXPECT_EQ(m_descriptor.metadata.source, PluginSource::kExternal);
    EXPECT_EQ(m_descriptor.metadata.adapter, "model");
    const auto result = Execute(Invocation(R"({"value":7})"), m_instanceId);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).result.InlineData(), R"({"echo":{"value":7}})");
    const auto& receipt = std::get<ExecutionSuccess>(result.value).receipt;
    ASSERT_FALSE(receipt.pluginInstanceId.empty());
    if (!receipt.pluginInstanceId.empty()) {
        EXPECT_EQ(receipt.pluginInstanceId, m_instanceId);
        EXPECT_EQ(receipt.target.packageDigest, m_descriptor.release.packageDigest);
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
    const auto timedOut = Execute(dcp::test::CloneInvocation(slow), m_instanceId);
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
    ASSERT_FALSE(receipt.pluginInstanceId.empty());
    if (!receipt.pluginInstanceId.empty()) {
        EXPECT_EQ(receipt.pluginInstanceId, m_instanceId);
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
    ASSERT_FALSE(receipt.pluginInstanceId.empty());
    if (!receipt.pluginInstanceId.empty()) {
        EXPECT_EQ(receipt.target.packageDigest, m_descriptor.release.packageDigest);
        EXPECT_EQ(receipt.target.version, "release.2");
        EXPECT_EQ(receipt.pluginInstanceId, m_instanceId);
    }
    auto different = Invocation("{}");
    different.target.packageDigest.assign(64, 'b');
    EXPECT_EQ(master.Execute(dcp::test::CloneInvocation(different)).Code(), ExecutionCode::kNotFound);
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
    const auto timeout = master.Execute(dcp::test::CloneInvocation(invocation));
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

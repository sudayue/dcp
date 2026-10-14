/** @file ModelProcessTest.cpp
 * @brief 正式 Model 子进程的 v10 订阅执行、实际实例和停止行为。
 */
#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <functional>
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
#include <nlohmann/json.hpp>
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>

#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "contracts/PluginContract.h"
#include "execution/ExecutionControlClient.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/identity/Uuid.h"
#include "job/NodeExecutionClient.h"
#include "job/TaskControlRpc.h"
#include "job/TaskCoordinator.h"
#include "node/NodeControlRpc.h"
#include "node/NodeProbeClient.h"
#include "node/NodeService.h"
#include "plugins/framework/execution/PluginTaskRpcBinding.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "plugins/model/ModelPackage.h"
#include "projection/RuntimeDb.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginCapabilitiesTestSupport.h"
#include "support/PortUtils.h"
#include "task_lifecycle_v10.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskInvocationClient.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {
using execution_contract::BoundExecution;
using execution_contract::ExecutionCode;
using execution_contract::ExecutionOutcome;

std::optional<std::string> ProjectedPluginInstance(
    const std::filesystem::path& databasePath, const std::string& endpoint
)
{
    sqlite3* rawDatabase = nullptr;
    const auto opened = sqlite3_open_v2(databasePath.c_str(), &rawDatabase, SQLITE_OPEN_READONLY, nullptr);
    const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(rawDatabase, sqlite3_close);
    if (opened != SQLITE_OK) {
        return std::nullopt;
    }
    sqlite3_stmt* rawStatement = nullptr;
    constexpr const char* kInstanceSql =
        "SELECT plugin_instance_id FROM plugin_runtime JOIN worker_runtime USING(worker_endpoint) "
        "WHERE plugin_endpoint=? AND plugin_id='model.test.1' AND status='ONLINE'";
    const auto prepared = sqlite3_prepare_v2(database.get(), kInstanceSql, -1, &rawStatement, nullptr);
    const std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> statement(rawStatement, sqlite3_finalize);
    if (prepared != SQLITE_OK ||
        sqlite3_bind_text(statement.get(), 1, endpoint.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_step(statement.get()) != SQLITE_ROW) {
        return std::nullopt;
    }
    const auto* instance = sqlite3_column_text(statement.get(), 0);
    return instance ? std::optional<std::string>(reinterpret_cast<const char*>(instance)) : std::nullopt;
}

ExecutionOutcome ConsumeTask(TaskOutcome outcome, std::size_t maxResultSize)
{
    if (!outcome.IsSucceeded()) {
        return {std::get<ExecutionFailure>(std::move(outcome.value)), std::move(outcome.message)};
    }
    auto& success = std::get<TaskSuccess>(outcome.value);
    auto bytes = std::move(success.result).TakeBytes(maxResultSize);
    if (const auto* failure = std::get_if<storage::FileFailure>(&bytes)) {
        return ExecutionOutcome::Failed(ExecutionCode::kInternal, failure->message);
    }
    return ExecutionOutcome::Succeeded(
        success.resultEncoding, std::get<std::string>(std::move(bytes)), std::move(outcome.message),
        std::move(success.receipt)
    );
}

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
    explicit ModelWorker(std::chrono::milliseconds timeout = std::chrono::milliseconds(120000))
    {
        m_root = std::filesystem::temp_directory_path() / ("dcp-model-worker-" + GenerateUuidV4());
        m_options.role = PlatformRole::kCombined;
        m_options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        m_options.httpPort = test::AllocateAvailablePort();
        m_options.projection.dbPath = m_root / "runtime.db";
        m_options.results.directory = m_root / "results";
        m_options.results.minFreeSize = 0;
        m_options.invocationTimeout = timeout;
        m_options.payloadDirectory = m_root / "payload";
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
    std::string InstanceId() const { return m_app->InstanceId(); }
    std::optional<std::string> PluginInstance(const std::string& endpoint) const
    {
        return ProjectedPluginInstance(m_options.projection.dbPath, endpoint);
    }
    std::size_t PluginCount() const
    {
        dcp::test::HttpClient client("127.0.0.1", m_options.httpPort);
        const auto response = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/model.test.1");
        return response.response && response.response->statusCode == 200 ? 1 : 0;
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
    bool WaitForTaskDrain() const
    {
        dcp::test::HttpClient client("127.0.0.1", m_options.httpPort);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/metrics");
            if (response.response && response.response->statusCode == 200 &&
                nlohmann::json::parse(response.response->body).at("tasks").at("records") == 0) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return false;
    }
    ExecutionOutcome Execute(const BoundExecution& invocation)
    {
        dcp::test::HttpClient client("127.0.0.1", m_options.httpPort);
        const auto submitted = client.Request(
            brpc::HTTP_METHOD_POST,
            "/api/dcp/v4/plugins/" + invocation.target.pluginId + "/" + invocation.request.operation,
            invocation.request.inputData, "application/json"
        );
        if (!submitted.response || submitted.response->statusCode != 202) {
            if (submitted.response && submitted.response->statusCode == 503) {
                return ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "正式 HTTP 接纳容量不足");
            }
            return ExecutionOutcome::Failed(ExecutionCode::kNotFound, "正式 HTTP 接纳失败");
        }
        const auto admitted = nlohmann::json::parse(submitted.response->body);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = client.Request(brpc::HTTP_METHOD_GET, admitted.at("status_url").get<std::string>());
            if (!response.response || response.response->statusCode != 200) {
                continue;
            }
            const auto status = nlohmann::json::parse(response.response->body);
            if (status.at("state") == "succeeded") {
                const auto result = client.Request(brpc::HTTP_METHOD_GET, admitted.at("result_url").get<std::string>());
                if (!result.response || result.response->statusCode != 200) {
                    return ExecutionOutcome::Failed(ExecutionCode::kInternal, "正式结果下载失败");
                }
                return ExecutionOutcome::Succeeded(
                    execution_contract::PayloadEncoding::kJson, result.response->body, {},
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
        storage::FileStoreOptions storage;
        storage.directory = database.parent_path() / ("model-source-" + GenerateUuidV4());
        storage.minFreeSize = 0;
        m_streams = std::make_unique<TaskStream>(TaskStreamOptions{std::make_shared<storage::FileStore>(storage)});
        TaskExecutionPort port = [this](
                                     NodeDispatchTarget target, BoundExecution invocation, TaskTimePoint deadline,
                                     TaskPayloadReceiverFactory receiveResult, TaskDone done
                                 ) {
            auto metadata = test::Authorization(invocation);
            auto input = payload::Payload(std::move(invocation.request.inputData));
            m_client.ExecuteTaskAsync(
                target, std::move(metadata), std::move(input), deadline, *m_streams, std::move(receiveResult),
                std::move(done)
            );
        };
        m_tasks = std::make_unique<TaskCoordinator>(m_controlId, m_workers, std::move(port));
        m_tasks->ConfigureLifecycle([](const NodeDispatchTarget& target, const std::string& taskId,
                                       ExecutionCode reason) {
            ExecutionControlClient control(target.endpoint);
            return control.Cancel(taskId, reason, target.nodeInstanceId);
        });
        m_taskRpc = std::make_unique<TaskControlRpc>(*m_tasks, m_controlId, 1024 * 1024);
    }
    ~ModelMaster()
    {
        m_tasks->Close();
        m_streams->Close();
        EXPECT_TRUE(m_streams->WaitDrained(std::chrono::seconds(2)));
        EXPECT_TRUE(m_tasks->WaitDrained(std::chrono::seconds(2)));
        m_server.Stop(0);
        m_server.Join();
        m_workers.Stop();
        m_database.Close();
    }
    bool Start()
    {
        return m_database.Initialize(getpid()) == RuntimeDbInitResult::kReady && m_workers.Start() &&
               m_server.AddService(&m_rpc, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_taskRpc->RegisterServices(m_server) && m_server.Start("127.0.0.1:0", nullptr) == 0;
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    std::optional<std::string> PluginInstance(const std::string& endpoint) const
    {
        for (const auto& node : m_workers.CaptureSnapshot()) {
            if (!node.online) {
                continue;
            }
            for (const auto& plugin : node.instances) {
                if (plugin.rpcEndpoint == endpoint) {
                    return plugin.instanceId;
                }
            }
        }
        return std::nullopt;
    }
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
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(call.remainingTimeout);
        if (auto failure = m_tasks->AdmitRoot(rootId, call, deadline)) {
            return std::move(*failure);
        }
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto future = promise->get_future();
        const auto maxResultSize = call.maxResultSize;
        m_tasks->ExecuteRoot(
            rootId, std::move(call), deadline, {},
            [this, promise, rootId, maxResultSize](TaskOutcome outcome) {
                promise->set_value(ConsumeTask(std::move(outcome), maxResultSize));
                m_tasks->FinishRoot(rootId);
            }
        );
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
    std::unique_ptr<TaskStream> m_streams;
    brpc::Server m_server;
};

class ModelProcessTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_root = std::filesystem::temp_directory_path() / ("dcp-model-v10-" + GenerateUuidV4());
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

    void Register(const std::string& function, const std::string& abi, std::size_t resultSize = 1024)
    {
        std::ofstream metadata(m_package / "model_info.json");
        metadata << nlohmann::json{
            {"name", "进程测试模型"},
            {"model_version", "V1.5"},
            {"dynamic_link_lib_name", "libtest_algo.so"},
            {"calc_function_name", function},
            {"calc_func_signature", abi},
            {"max_result_bytes", resultSize}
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
                database.get(), "INSERT INTO plugin VALUES('model.test.1','进程测试','model','test','1');", nullptr,
                nullptr, nullptr
            ),
            SQLITE_OK
        );
        const auto sql = "INSERT INTO plugin_release VALUES('model.test.1','1.5','" + package->packageDigest +
                         "','进程测试模型','1.5');";
        ASSERT_EQ(sqlite3_exec(database.get(), sql.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
        m_descriptor.release = {"model.test.1", "1.5", package->packageDigest};
        m_descriptor.displayName = "进程测试模型";
        m_descriptor.operations = {{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson}};
        m_descriptor.limits.maxRunning = package->maxRunning;
        m_descriptor.limits.maxQueued = package->maxQueued;
        m_descriptor.limits.maxInputSize = package->maxPayloadSize;
        m_descriptor.limits.maxResultSize = package->maxResultSize;
    }

    void Start(
        const std::vector<std::string>& extra = {}, std::function<std::optional<std::string>()> observeInstance = {}
    )
    {
        std::vector<std::string> arguments{
            DCP_MODEL_PATH,
            "--model_dir=" + m_package.string(),
            "--plugin_id=model.test.1",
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
                m_ownedWorker = std::make_unique<ModelWorker>(m_invocationTimeout);
                ASSERT_TRUE(m_ownedWorker->Start());
            }
            arguments.push_back("--platform_endpoint=" + m_ownedWorker->Endpoint());
            arguments.push_back("--heartbeat_interval=20");
            observeInstance = [this] { return m_ownedWorker->PluginInstance(m_endpoint); };
        }
        arguments.insert(arguments.end(), extra.begin(), extra.end());
        ASSERT_TRUE(observeInstance);
        ASSERT_TRUE(m_process.Start(std::move(arguments)));
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        std::string startupDiagnostic;
        m_instanceId.clear();
        while (std::chrono::steady_clock::now() < deadline) {
            // 登记/投影只提供待核验实例；准确 Query 才确认当前进程，正式路由不读取投影。
            const auto observedInstance = observeInstance();
            if (!observedInstance || !IsValidUuid(*observedInstance)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            execution::v10::QueryExecutionStateRequest request;
            request.set_task_id(GenerateUuidV4());
            request.set_expected_instance_id(*observedInstance);
            execution::v10::ExecutionStateResponse response;
            brpc::Controller controller;
            execution::v10::ExecutionControlService_Stub stub(&m_channel);
            stub.QueryExecutionState(&controller, &request, &response, nullptr);
            startupDiagnostic = controller.Failed() ? controller.ErrorText() : response.DebugString();
            if (!controller.Failed() && response.has_unknown() && response.unknown()) {
                m_instanceId = *observedInstance;
                if (m_ownedWorker) {
                    ASSERT_TRUE(m_ownedWorker->WaitForPlugin());
                }
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        FAIL() << "Model 进程未在限定时间内完成启动并提供准确实例状态查询：" << startupDiagnostic;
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
        masterOptions.results.minFreeSize = 0;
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
        ASSERT_NO_FATAL_FAILURE(Start(
            {"--platform_endpoint=" + workerOptions.rpcEndpoint, "--heartbeat_interval=20"},
            [&] { return ProjectedPluginInstance(masterOptions.projection.dbPath, m_endpoint); }
        ));
        dcp::test::HttpClient client("127.0.0.1", masterOptions.httpPort);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool discovered = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/model.test.1");
            if (response.response && response.response->statusCode == 200) {
                const auto release = nlohmann::json::parse(response.response->body).at("releases").at(0);
                EXPECT_FALSE(release.contains("source"));
                EXPECT_FALSE(release.contains("adapter"));
                EXPECT_EQ(release.at("package_digest"), m_descriptor.release.packageDigest);
                discovered = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ASSERT_TRUE(discovered);
        const auto submitted = client.Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/model.test.1/model.invoke", R"({"value":47})",
            "application/json"
        );
        ASSERT_TRUE(submitted.response) << submitted.transportError;
        ASSERT_EQ(submitted.response->statusCode, 202) << submitted.response->body;
        const auto admitted = nlohmann::json::parse(submitted.response->body);
        std::optional<nlohmann::json> terminal;
        const auto finishDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < finishDeadline) {
            const auto response = client.Request(brpc::HTTP_METHOD_GET, admitted.at("status_url").get<std::string>());
            if (response.response && response.response->statusCode == 200) {
                auto status = nlohmann::json::parse(response.response->body);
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
        const auto result = client.Request(brpc::HTTP_METHOD_GET, admitted.at("result_url").get<std::string>());
        ASSERT_TRUE(result.response) << result.transportError;
        if (expectedFailure) {
            EXPECT_EQ(terminal->at("state"), "failed");
            EXPECT_EQ(terminal->at("error").at("external_code"), 17);
            EXPECT_EQ(terminal->at("error").at("diagnostics"), R"({"diagnostic":"test"})");
            EXPECT_EQ(result.response->statusCode, 409);
            EXPECT_FALSE(terminal->contains("result_bytes"));
        } else {
            EXPECT_EQ(terminal->at("state"), "succeeded");
            EXPECT_EQ(terminal->at("execution_receipt").at("plugin_instance_id"), m_instanceId);
            EXPECT_EQ(result.response->statusCode, 200);
            EXPECT_EQ(result.response->body, R"({"echo":{"value":47}})");
            EXPECT_EQ(result.response->HeaderValue("DCP-Plugin-Instance-Id"), m_instanceId);
            EXPECT_EQ(result.response->HeaderValue("Content-Type"), "application/json");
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
            GenerateUuidV4(), "model.invoke", execution_contract::PayloadEncoding::kJson, std::move(input)
        };
        invocation.remainingTimeout = 1000;
        invocation.maxResultSize = m_descriptor.limits.maxResultSize;
        return invocation;
    }

    ExecutionOutcome Execute(const BoundExecution& invocation, const std::string& instanceId)
    {
        if (m_ownedWorker && instanceId == m_instanceId) {
            return m_ownedWorker->Execute(invocation);
        }
        auto stale = test::CloneInvocation(invocation);
        const auto root = GenerateUuidV4();
        if (!m_ownedWorker) {
            return ExecutionOutcome::Rejected(ExecutionCode::kInvalidArgument, "旧实例授权验证需要所属执行节点");
        }
        stale.binding = {root, root, GenerateUuidV4(), m_ownedWorker->InstanceId(), instanceId};
        auto metadata = test::Authorization(stale);
        metadata.requesterInstanceId = instanceId;
        TaskInvocationClient client(m_ownedWorker->Endpoint(), BindPluginTaskRpc(), instanceId, 1500);
        auto rejection = client.ClaimExecution(metadata, m_ownedWorker->InstanceId());
        if (!rejection) {
            return ExecutionOutcome::Failed(ExecutionCode::kInternal, "未登记的旧实例任务被错误授权");
        }
        return std::move(rejection.value());
    }

    std::filesystem::path m_root;
    std::filesystem::path m_package;
    std::filesystem::path m_database;
    std::string m_endpoint;
    std::string m_instanceId;
    PluginDefinition m_descriptor;
    brpc::Channel m_channel;
    std::unique_ptr<ModelWorker> m_ownedWorker;
    ModelProcess m_process;
    std::chrono::milliseconds m_invocationTimeout{120000};
};

TEST_F(ModelProcessTest, StringRefExecutesThroughFormalBinaryWithExactReleaseReceipt)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    ASSERT_NO_FATAL_FAILURE(Start());
    EXPECT_EQ(m_descriptor.release.pluginId, "model.test.1");
    EXPECT_EQ(m_descriptor.release.version, "1.5");
    const auto result = Execute(Invocation(R"({"value":7})"), m_instanceId);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(result.value).resultData, R"({"echo":{"value":7}})");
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
    EXPECT_EQ(std::get<ExecutionSuccess>(Execute(Invocation("{}"), m_instanceId).value).resultData, R"({"echo":{}})");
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
    EXPECT_EQ(Execute(Invocation("{}"), originalInstance).Code(), ExecutionCode::kInvalidArgument);
    EXPECT_TRUE(Execute(Invocation("{}"), m_instanceId).IsSucceeded());
}

TEST_F(ModelProcessTest, CallerTimeoutKeepsActualSlotUntilAlgorithmFinishes)
{
    m_invocationTimeout = std::chrono::milliseconds(1000);
    ASSERT_NO_FATAL_FAILURE(Register("SolveGatedStringRef", "string_ref"));
    ASSERT_NO_FATAL_FAILURE(Start({"--max_queued=0", "--execution_timeout=0"}));
    const auto gatePath = m_root / "execution-gate";
    struct ReleaseGate
    {
        std::filesystem::path path;
        ~ReleaseGate() { std::ofstream(path.string() + ".release") << "退出\n"; }
    } release{gatePath};
    auto slow = Invocation(nlohmann::json(gatePath.string()).dump());
    auto running = std::async(std::launch::async, [&] { return Execute(slow, m_instanceId); });
    const auto startedDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!std::filesystem::exists(gatePath.string() + ".started") &&
           std::chrono::steady_clock::now() < startedDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!std::filesystem::exists(gatePath.string() + ".started")) {
        const auto rejected = running.get();
        std::ifstream log(m_root / "model.log");
        const std::string diagnostic((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
        FAIL() << "算法未进入：" << rejected.message << "；插件日志：" << diagnostic;
        return;
    }
    const auto timedOut = running.get();
    EXPECT_EQ(timedOut.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(timedOut.ExecutionMayContinue());
    EXPECT_EQ(Execute(slow, m_instanceId).Code(), ExecutionCode::kUnavailable);
    std::ofstream(gatePath.string() + ".release") << "退出\n";
    ASSERT_TRUE(m_ownedWorker->WaitForTaskDrain());
    EXPECT_TRUE(Execute(slow, m_instanceId).IsSucceeded());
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
    ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + worker.Endpoint(), "--heartbeat_interval=20"}, [&] {
        return worker.PluginInstance(m_endpoint);
    }));
    ASSERT_TRUE(worker.WaitForPlugin());
    const auto outcome = worker.Execute(Invocation(R"({"value":9})"));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).resultData, R"({"echo":{"value":9}})");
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
    ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + worker.Endpoint()}, [&] {
        return worker.PluginInstance(m_endpoint);
    }));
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
    ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + options.rpcEndpoint, "--heartbeat_interval=20"}, [&] {
        return master.PluginInstance(m_endpoint);
    }));
    ASSERT_TRUE(master.WaitForPlugin());
    master.CloseProjection();
    const auto outcome = master.Execute(Invocation(R"({"value":23})"));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).resultData, R"({"echo":{"value":23}})");
    const auto& receipt = std::get<ExecutionSuccess>(outcome.value).receipt;
    ASSERT_FALSE(receipt.pluginInstanceId.empty());
    if (!receipt.pluginInstanceId.empty()) {
        EXPECT_EQ(receipt.target.packageDigest, m_descriptor.release.packageDigest);
        EXPECT_EQ(receipt.target.version, "1.5");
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
    ASSERT_NO_FATAL_FAILURE(Start({"--platform_endpoint=" + options.rpcEndpoint}, [&] {
        return master.PluginInstance(m_endpoint);
    }));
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
    ASSERT_NO_FATAL_FAILURE(Start(
        {"--platform_endpoint=" + options.rpcEndpoint, "--max_queued=0", "--execution_timeout=0"},
        [&] { return master.PluginInstance(m_endpoint); }
    ));
    ASSERT_TRUE(master.WaitForPlugin());
    auto invocation = Invocation(R"({"sleep_ms":250})");
    invocation.remainingTimeout = 40;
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

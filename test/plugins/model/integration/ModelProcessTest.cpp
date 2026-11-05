/** @file ModelProcessTest.cpp
 * @brief 正式 Model 子进程的 v13 直接交付、实际实例和停止行为。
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
#include <yaml-cpp/yaml.h>

#include "HttpClient.h"
#include "application/PlatformApp.h"
#include "contracts/PluginRegistration.h"
#include "execution/ExecutionControlClient.h"
#include "execution/NodeExecutionRpc.h"
#include "execution/NodeExecutionService.h"
#include "execution/PluginRegistrationRpc.h"
#include "infra/config/YamlReader.h"
#include "infra/identity/Uuid.h"
#include "job/JobExecutor.h"
#include "node/NodeControlRpc.h"
#include "node/NodeProbeClient.h"
#include "node/NodeService.h"
#include "plugins/framework/api/ExecutorOutcome.h"
#include "plugins/framework/delivery/PluginTaskRpcBinding.h"
#include "plugins/framework/registration/PluginRegistrationClient.h"
#include "plugins/model/ModelPackage.h"
#include "projection/RuntimeDb.h"
#include "support/InvocationTestSupport.h"
#include "support/PluginRegistrationTestSupport.h"
#include "support/PortUtils.h"
#include "support/RootCallTestSupport.h"
#include "task/TaskControlRpc.h"
#include "task/TaskCoordinator.h"
#include "task/TaskPublication.h"
#include "task_lifecycle.pb.h"
#include "transport/ExecutionCodec.h"
#include "transport/TaskExecution.h"
#include "transport/TaskInvocationClient.h"

namespace dcp::plugin {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;
namespace {
using dcp::BoundExecution;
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

    bool Start(std::vector<std::string> arguments, const std::filesystem::path& workingDirectory)
    {
        if (m_processId > 0 || arguments.empty()) {
            return false;
        }
        std::vector<char*> argv;
        for (auto& argument : arguments) {
            argv.push_back(argument.data());
        }
        argv.push_back(nullptr);
        posix_spawn_file_actions_t actions;
        if (posix_spawn_file_actions_init(&actions) != 0) {
            return false;
        }
        const auto changed = posix_spawn_file_actions_addchdir_np(&actions, workingDirectory.c_str());
        posix_spawnattr_t attributes;
        if (posix_spawnattr_init(&attributes) != 0) {
            posix_spawn_file_actions_destroy(&actions);
            return false;
        }
        const auto configured = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSID);
        const auto started = changed == 0 && configured == 0 &&
                             posix_spawn(&m_processId, argv.front(), &actions, &attributes, argv.data(), environ) == 0;
        posix_spawnattr_destroy(&attributes);
        posix_spawn_file_actions_destroy(&actions);
        if (started) {
            m_processGroupId = m_processId;
        }
        return started;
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
        if (m_processGroupId > 0) {
            kill(-m_processGroupId, SIGKILL);
            m_processGroupId = -1;
        }
    }

private:
    pid_t m_processId = -1;
    pid_t m_processGroupId = -1;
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
        m_options.invocationTimeout = timeout;
        m_options.payloadDirectory = m_root / "payload";
        m_options.resultCacheDirectory = m_root / "results";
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
    std::optional<std::string> ReadPublishedVersion() const
    {
        dcp::test::HttpClient client("127.0.0.1", m_options.httpPort);
        const auto response = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/model.test.1");
        if (!response.response || response.response->statusCode != 200) {
            return std::nullopt;
        }
        return nlohmann::json::parse(response.response->body).at("releases").at(0).at("version").get<std::string>();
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
    ExecutorOutcome Execute(const BoundExecution& invocation)
    {
        dcp::test::HttpClient client("127.0.0.1", m_options.httpPort);
        const auto submitted = client.Request(
            brpc::HTTP_METHOD_POST,
            "/api/dcp/v4/plugins/" + invocation.assignment.selection.release.pluginId + "/calculate",
            test::PayloadBytes(invocation.input), "application/json"
        );
        if (!submitted.response) {
            return ExecutorOutcome::Failed(ExecutionCode::kTransportFailure, "正式 HTTP 调用失败");
        }
        if (submitted.response->statusCode == 200) {
            if (!submitted.response->HeaderValue("Content-Length").empty() ||
                submitted.response->HeaderValue("Transfer-Encoding") != "chunked") {
                return ExecutorOutcome::Failed(ExecutionCode::kTransportFailure, "正式 HTTP 结果未使用分块发送");
            }
            return ExecutorOutcome::Succeeded(submitted.response->body);
        }
        const auto failure = nlohmann::json::parse(submitted.response->body);
        const auto name = failure.at("error_code").get<int>();
        auto code = ExecutionCode::kExecutionFailed;
        if (name == 402) {
            code = ExecutionCode::kTimeout;
        } else if (name == 201) {
            code = ExecutionCode::kUnavailable;
        } else if (name == 401) {
            code = ExecutionCode::kTransportFailure;
        } else if (name == 102) {
            code = ExecutionCode::kNotFound;
        } else if (name == 101) {
            code = ExecutionCode::kInvalidArgument;
        } else if (name == 501) {
            code = ExecutionCode::kInternal;
        }
        return ExecutorOutcome::Failed(code, failure.at("error_message"));
    }

private:
    std::filesystem::path m_root;
    PlatformOptions m_options = [] {
        PlatformOptions profile;

        return profile;
    }();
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
        TaskPublicationOptions publication;
        publication.streams.files = std::make_shared<storage::FileStore>(storage);
        m_publication = std::make_unique<TaskPublication>(m_workers, std::move(publication));
        TaskExecutionPort port = [this](
                                     NodeDispatchTarget target, BoundExecution invocation,
                                     TaskPayloadReceiverFactory receiveResult, TaskDone done
                                 ) {
            m_publication->Execute(target, std::move(invocation), std::move(receiveResult), std::move(done));
        };
        m_tasks = std::make_unique<TaskCoordinator>(m_controlId, m_workers, std::move(port));
        m_tasks->ConfigureLifecycle(
            [this](const NodeDispatchTarget& target, const std::string& taskId, ExecutionCode reason) {
                return m_publication->Cancel(target, taskId, reason);
            }
        );
        m_publication->BindCoordinator(*m_tasks);
        m_taskRpc = std::make_unique<TaskControlRpc>(*m_tasks, *m_publication, m_controlId, 1024 * 1024);
        m_workers.SetCapacityChanged([this] {
            m_tasks->NotifyCapacityChanged();
            m_executor.Wake();
        });
    }
    ~ModelMaster()
    {
        m_executor.Close();
        m_tasks->Close();
        m_taskRpc->CloseStreams();
        m_publication->Close();
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        EXPECT_TRUE(m_taskRpc->WaitStreamsDrained(std::chrono::seconds(2)));
        EXPECT_TRUE(m_publication->WaitDrainedUntil(deadline));
        EXPECT_TRUE(m_tasks->WaitDrained(std::chrono::seconds(2)));
        m_executor.Stop();
        m_server.Stop(0);
        m_server.Join();
        m_workers.Stop();
        m_workers.SetCapacityChanged({});
        m_database.Close();
    }
    bool Start()
    {
        return m_database.Initialize(getpid()) == RuntimeDbInitResult::kReady && m_workers.Start() &&
               m_executor.Start() && m_server.AddService(&m_rpc, brpc::SERVER_DOESNT_OWN_SERVICE) == 0 &&
               m_taskRpc->RegisterServices(m_server) && m_server.Start("127.0.0.1:0", nullptr) == 0;
    }
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_server.listen_address().port); }
    std::optional<std::string> PluginInstance(const std::string& endpoint) const
    {
        for (const auto& node : m_workers.CaptureSnapshot()) {
            if (!node.online) {
                continue;
            }
            for (const auto& plugin : node.Instances()) {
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
            if (!std::get<std::vector<dcp::AvailablePluginPublication>>(m_workers.ListPluginPublications()).empty()) {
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
        const auto rootId = GenerateUuidV4();
        const auto deadline = call.deadline;
        const auto prepared = test::PrepareRootCall(m_workers, call, deadline);
        if (auto failure = m_tasks->AdmitRoot(
                rootId, {prepared.requestId, prepared.selected, deadline, prepared.inputData.size()}
            )) {
            return std::move(*failure);
        }
        auto promise = std::make_shared<std::promise<ExecutionOutcome>>();
        auto future = promise->get_future();
        const auto maxResultSize = call.selected.maxResultSize;
        auto input = std::make_shared<payload::Payload>(std::move(call.inputData));
        const bool accepted = m_executor.TrySubmit(
            {[this, rootId, input](TaskDone done) {
                 return m_tasks->TryExecuteRoot(rootId, *input, {{}, std::move(done), {}});
             },
             [this, promise, rootId, maxResultSize](TaskOutcome outcome) {
                 promise->set_value(ConsumeTask(std::move(outcome), maxResultSize));
                 m_tasks->FinishRoot(rootId);
             },
             [this, promise, rootId] {
                 promise->set_value(ExecutionOutcome::Rejected(ExecutionCode::kStopping, "测试调度停止"));
                 m_tasks->FinishRoot(rootId);
             },
             input->ByteSize(), rootId}
        );
        if (!accepted) {
            m_tasks->FinishRoot(rootId);
            return ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "测试待调度队列已满");
        }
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
    std::unique_ptr<TaskPublication> m_publication;
    std::unique_ptr<TaskCoordinator> m_tasks;
    JobExecutor m_executor;
    std::unique_ptr<TaskControlRpc> m_taskRpc;
    brpc::Server m_server;
};

class ModelProcessTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_root = std::filesystem::temp_directory_path() / ("dcp-model-v13-" + GenerateUuidV4());
        m_package = m_root / "model";
        m_database = m_root / "data/db/plugin.db";
        std::filesystem::create_directories(m_database.parent_path());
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

    void Register(
        const std::string& function, const std::string& abi, std::size_t resultSize = 1024, std::size_t queueDepth = 64
    )
    {
        std::ofstream metadata(m_package / "model_info.json");
        metadata << nlohmann::json{
            {"name", "进程测试模型"},         {"function_type", "TEST"},
            {"model_version", "V1.5"},        {"dynamic_link_lib_name", "libtest_algo.so"},
            {"calc_function_name", function}, {"calc_func_signature", abi},
            {"max_result_bytes", resultSize}, {"max_queue_depth", queueDepth}
        }.dump();
        metadata.close();
        std::string error;
        const auto package = ModelPackage::Read(m_package, error);
        ASSERT_TRUE(package) << error;
        if (!package) {
            return;
        }
        sqlite3* rawDatabase = nullptr;
        const auto opened = sqlite3_open(m_database.c_str(), &rawDatabase);
        const std::unique_ptr<sqlite3, decltype(&sqlite3_close)> database(rawDatabase, &sqlite3_close);
        ASSERT_EQ(opened, SQLITE_OK);
        std::ifstream schemaFile(DCP_PLUGIN_SCHEMA_PATH);
        ASSERT_TRUE(schemaFile);
        const std::string schema((std::istreambuf_iterator<char>(schemaFile)), std::istreambuf_iterator<char>());
        ASSERT_EQ(sqlite3_exec(database.get(), schema.c_str(), nullptr, nullptr, nullptr), SQLITE_OK);
        ASSERT_EQ(
            sqlite3_exec(
                database.get(),
                "INSERT INTO plugin VALUES('model.test.1','进程测试','model','test','1','进程测试模型');", nullptr,
                nullptr, nullptr
            ),
            SQLITE_OK
        );
        m_advertisement.contract.release = {"model.test.1", package->modelVersion};
        m_advertisement.displayName = "进程测试模型";
        m_advertisement.contract.operations = {{"model.invoke", PayloadEncoding::kJson, PayloadEncoding::kJson}};
        m_advertisement.publishedLimits.maxActiveExecutions = package->maxRunning;
        m_advertisement.publishedLimits.maxQueuedTasks = package->maxQueued;
        m_advertisement.publishedLimits.maxInputBytes = package->maxPayloadSize;
        m_advertisement.publishedLimits.maxResultBytes = package->maxResultSize;
    }

    void Start(
        const std::string& platformEndpoint = {}, std::function<std::optional<std::string>()> observeInstance = {}
    )
    {
        nlohmann::json configuration{
            {"model_dir", m_package.string()},

            {"endpoint", m_endpoint},
            {"platform_endpoint", platformEndpoint},
            {"execution_timeout", m_executionTimeout.count()}
        };
        if (platformEndpoint.empty()) {
            if (!m_ownedWorker) {
                m_ownedWorker = std::make_unique<ModelWorker>(m_invocationTimeout);
                ASSERT_TRUE(m_ownedWorker->Start());
            }
            configuration["platform_endpoint"] = m_ownedWorker->Endpoint();
            observeInstance = [this] { return m_ownedWorker->PluginInstance(m_endpoint); };
        }
        const auto configPath = m_root / "model.yaml";
        std::ofstream(configPath) << configuration;
        std::vector<std::string> arguments{DCP_MODEL_PATH, "--config=" + configPath.string()};
        ASSERT_TRUE(observeInstance);
        ASSERT_TRUE(m_process.Start(std::move(arguments), m_root));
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
            dcp::execution::QueryExecutionStateRequest request;
            request.set_task_id(GenerateUuidV4());
            request.set_expected_instance_id(*observedInstance);
            dcp::execution::ExecutionStateResponse response;
            brpc::Controller controller;
            dcp::execution::ExecutionControlService_Stub stub(&m_channel);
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

    void CheckHttpAbi(
        const std::string& function, const std::string& abi, bool expectedFailure = false,
        std::optional<int> successCode = std::nullopt
    )
    {
        // 超过短字符串容量，覆盖 C++17 算法分配、C++20 宿主读取及释放的真实 HTTP 路径。
        const auto input = R"({"text":")" + std::string(64 * 1024, 'x') + R"(海洋模型声场"})";
        const std::size_t maxResultBytes = 128 * 1024;
        ASSERT_NO_FATAL_FAILURE(Register(function, abi, maxResultBytes));
        if (successCode) {
            nlohmann::json metadata;
            {
                std::ifstream file(m_package / "model_info.json");
                file >> metadata;
            }
            metadata["success_return_codes"] = *successCode;
            std::ofstream(m_package / "model_info.json") << metadata.dump();
        }
        PlatformOptions masterOptions;

        masterOptions.role = PlatformRole::kControl;
        masterOptions.httpPort = test::AllocateAvailablePort();
        masterOptions.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        masterOptions.projection.dbPath = m_root / "http-runtime.db";
        masterOptions.payloadDirectory = m_root / "http-inputs";
        masterOptions.resultCacheDirectory = m_root / "http-results";
        PlatformApp master(masterOptions);
        ASSERT_TRUE(master.Start());
        PlatformOptions workerOptions;

        workerOptions.role = PlatformRole::kExecution;
        workerOptions.projection.dbPath = m_root / "http-worker-runtime.db";
        workerOptions.payloadDirectory = m_root / "http-worker-inputs";
        workerOptions.controlEndpoint = masterOptions.rpcEndpoint;
        workerOptions.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        workerOptions.registration.heartbeatInterval = std::chrono::milliseconds(20);
        PlatformApp worker(workerOptions);
        ASSERT_TRUE(worker.Start());
        ASSERT_NO_FATAL_FAILURE(Start(workerOptions.rpcEndpoint, [&] {
            return ProjectedPluginInstance(masterOptions.projection.dbPath, m_endpoint);
        }));
        dcp::test::HttpClient client("127.0.0.1", masterOptions.httpPort);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        bool discovered = false;
        while (std::chrono::steady_clock::now() < deadline) {
            const auto response = client.Request(brpc::HTTP_METHOD_GET, "/api/dcp/v4/plugins/model.test.1");
            if (response.response && response.response->statusCode == 200) {
                const auto release = nlohmann::json::parse(response.response->body).at("releases").at(0);
                EXPECT_FALSE(release.contains("source"));
                EXPECT_FALSE(release.contains("adapter"));
                EXPECT_FALSE(release.contains("package_digest"));
                discovered = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        ASSERT_TRUE(discovered);
        const auto submitted = client.Request(
            brpc::HTTP_METHOD_POST, "/api/dcp/v4/plugins/model.test.1/calculate", input, "application/json"
        );
        ASSERT_TRUE(submitted.response) << submitted.transportError;
        if (!submitted.response) {
            return;
        }
        const auto& response = *submitted.response;
        if (expectedFailure) {
            ASSERT_EQ(response.statusCode, 500) << response.body;
            const auto failure = nlohmann::json::parse(response.body);
            EXPECT_EQ(failure, (nlohmann::json{{"error_code", 301}, {"error_message", "返回值 17"}}));
        } else {
            ASSERT_EQ(response.statusCode, 200) << response.body;
            EXPECT_EQ(response.body, "{\"echo\":" + input + "}");
            EXPECT_EQ(response.HeaderValue("Content-Type"), "application/json");
            EXPECT_TRUE(response.HeaderValue("Content-Length").empty());
            EXPECT_EQ(response.HeaderValue("Transfer-Encoding"), "chunked");
            EXPECT_TRUE(response.HeaderValue("DCP-Plugin-Instance-Id").empty());
            EXPECT_TRUE(response.HeaderValue("DCP-Package-Digest").empty());
            EXPECT_EQ(ProjectedPluginInstance(masterOptions.projection.dbPath, m_endpoint), m_instanceId);
        }
        m_process.SignalStop();
        EXPECT_EQ(m_process.Wait(std::chrono::seconds(3)), 0);
        worker.Stop();
        master.Stop();
    }

    BoundExecution Invocation(std::string input) const
    {
        BoundExecution invocation;
        invocation.assignment.selection.release = {
            m_advertisement.contract.release.pluginId, m_advertisement.contract.release.version
        };
        invocation.assignment.requestId = GenerateUuidV4();
        invocation.assignment.selectedOutputEncoding = m_advertisement.contract.operations.front().outputEncoding;
        invocation.assignment.selection.operation = "model.invoke";
        invocation.input = payload::Payload(std::move(input));

        invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1000);

        return invocation;
    }

    ExecutorOutcome Execute(const BoundExecution& invocation, const std::string& instanceId)
    {
        if (m_ownedWorker && instanceId == m_instanceId) {
            return m_ownedWorker->Execute(invocation);
        }
        auto stale = test::CloneInvocation(invocation);
        const auto root = GenerateUuidV4();
        if (!m_ownedWorker) {
            return ExecutorOutcome::Rejected(ExecutionCode::kInvalidArgument, "旧实例授权验证需要所属执行节点");
        }
        stale.assignment.binding = {root, root, GenerateUuidV4(), m_ownedWorker->InstanceId(), instanceId};
        auto metadata = test::Assignment(stale);

        TaskInvocationClient client(m_ownedWorker->Endpoint(), BindPluginTaskRpc(), instanceId, 1500);
        auto rejection = client.ClaimExecution(
            {metadata.binding.taskId, metadata.binding.pluginInstanceId, metadata.binding.nodeInstanceId},
            stale.deadline
        );
        if (!rejection) {
            return ExecutorOutcome::Failed(ExecutionCode::kInternal, "未登记的旧实例任务被错误授权");
        }
        auto rejected = std::move(rejection.value());
        return {std::get<ExecutionFailure>(std::move(rejected.value)), std::move(rejected.message)};
    }

    std::filesystem::path m_root;
    std::filesystem::path m_package;
    std::filesystem::path m_database;
    std::string m_endpoint;
    std::string m_instanceId;
    PluginAdvertisement m_advertisement;
    brpc::Channel m_channel;
    std::unique_ptr<ModelWorker> m_ownedWorker;
    ModelProcess m_process;
    std::chrono::milliseconds m_invocationTimeout{120000};
    std::chrono::seconds m_executionTimeout{120};
};

TEST_F(ModelProcessTest, VerifiesFormalModelWithDefaultConfiguration)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    const auto configPath = m_root / "model-defaults.yaml";
    std::ofstream(configPath) << nlohmann::json{{"model_dir", m_package.string()}};
    ASSERT_TRUE(m_process.Start({DCP_MODEL_PATH, "--config=" + configPath.string(), "--verify"}, m_root));
    EXPECT_EQ(m_process.Wait(std::chrono::seconds(5)), 0);
}

TEST_F(ModelProcessTest, StringRefExecutesThroughFormalBinaryWithExpectedPublication)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    ASSERT_NO_FATAL_FAILURE(Start());
    EXPECT_EQ(m_advertisement.contract.release.pluginId, "model.test.1");
    EXPECT_EQ(m_advertisement.contract.release.version, "1.5");
    const auto result = Execute(Invocation(R"({"value":7})"), m_instanceId);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutorSuccess>(result.value).result, R"({"echo":{"value":7}})");
    EXPECT_EQ(m_ownedWorker->PluginInstance(m_endpoint), m_instanceId);
}

TEST_F(ModelProcessTest, CstrExecutesThroughFormalBinary)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestCstr", "cstr"));
    ASSERT_NO_FATAL_FAILURE(Start());
    EXPECT_EQ(m_advertisement.publishedLimits.maxQueuedTasks, 64U);
    EXPECT_EQ(std::get<ExecutorSuccess>(Execute(Invocation("{}"), m_instanceId).value).result, R"({"echo":{}})");
}

TEST_F(ModelProcessTest, UpdatedPackageVersionPublishesWithoutChangingStaticIdentity)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveTestStringRef", "string_ref"));
    std::ifstream databaseBefore(m_database, std::ios::binary);
    const std::string original((std::istreambuf_iterator<char>(databaseBefore)), std::istreambuf_iterator<char>());
    databaseBefore.close();
    {
        std::ifstream input(m_package / "model_info.json");
        auto metadata = nlohmann::json::parse(input);
        input.close();
        metadata["model_version"] = "V9.7";
        std::ofstream(m_package / "model_info.json") << metadata.dump();
    }
    m_advertisement.contract.release.version = "9.7";
    ASSERT_NO_FATAL_FAILURE(Start());
    EXPECT_EQ(m_ownedWorker->ReadPublishedVersion(), "9.7");
    const auto result = Execute(Invocation(R"({"value":9})"), m_instanceId);
    ASSERT_TRUE(result.IsSucceeded()) << result.message;
    EXPECT_EQ(std::get<ExecutorSuccess>(result.value).result, R"({"echo":{"value":9}})");
    std::ifstream databaseAfter(m_database, std::ios::binary);
    const std::string actual((std::istreambuf_iterator<char>(databaseAfter)), std::istreambuf_iterator<char>());
    EXPECT_EQ(actual, original);
}

TEST_F(ModelProcessTest, ExternalErrorReturnsCodeInMessageWithoutRawDiagnostics)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveErrorCstr", "cstr"));
    ASSERT_NO_FATAL_FAILURE(Start());
    const auto outcome = Execute(Invocation("{}"), m_instanceId);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(outcome.message, "返回值 17");
    EXPECT_FALSE(std::get<ExecutionFailure>(outcome.value).externalCode);
    EXPECT_TRUE(std::get<ExecutionFailure>(outcome.value).diagnostics.empty());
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
    EXPECT_TRUE(Execute(Invocation("{}"), m_instanceId).IsSucceeded());
}

TEST_F(ModelProcessTest, CallerTimeoutKeepsActualSlotUntilAlgorithmFinishes)
{
    m_invocationTimeout =
        LoadPlatformOptions(YamlReader::FromNode(YAML::Load("platform: {invocation_timeout: 1}"))).invocationTimeout;
    ASSERT_NO_FATAL_FAILURE(Register("SolveGatedStringRef", "string_ref", 1024, 0));
    ASSERT_NO_FATAL_FAILURE(Start());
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
    // HTTP 不公开实际退出事实；下方通过忙实例拒绝验证计算槽仍被占用。
    // 统一执行不在控制端静态预留计算槽；禁用排队时忙实例明确拒绝新的任务。
    const auto busy = Execute(slow, m_instanceId);
    EXPECT_EQ(busy.Code(), ExecutionCode::kUnavailable) << busy.message;
    std::ofstream(gatePath.string() + ".release") << "退出\n";
    ASSERT_TRUE(m_ownedWorker->WaitForTaskDrain());
    const auto resumed = Execute(slow, m_instanceId);
    EXPECT_TRUE(resumed.IsSucceeded()) << resumed.message;
    ASSERT_TRUE(m_ownedWorker->WaitForTaskDrain());
}

TEST_F(ModelProcessTest, ConfiguredExecutionTimeoutFaultsRuntimeBeforeJobDeadline)
{
    m_executionTimeout = std::chrono::seconds(1);
    m_invocationTimeout = std::chrono::seconds(5);
    ASSERT_NO_FATAL_FAILURE(Register("SolveGatedStringRef", "string_ref"));
    ASSERT_NO_FATAL_FAILURE(Start());
    const auto gatePath = m_root / "watchdog-gate";
    struct ReleaseGate
    {
        std::filesystem::path path;
        ~ReleaseGate() { std::ofstream(path.string() + ".release") << "退出\n"; }
    } release{gatePath};
    const auto startedAt = std::chrono::steady_clock::now();
    const auto result = Execute(Invocation(nlohmann::json(gatePath.string()).dump()), m_instanceId);
    EXPECT_TRUE(std::filesystem::exists(gatePath.string() + ".started"));
    // 看门狗请求整代停止，HTTP 可能先观察到流关闭；故障退出码证明看门狗实际生效。
    EXPECT_FALSE(result.IsSucceeded());
    EXPECT_GE(std::chrono::steady_clock::now() - startedAt, std::chrono::milliseconds(900));
    std::ofstream(gatePath.string() + ".release") << "退出\n";
    EXPECT_EQ(m_process.Wait(std::chrono::seconds(4)), 2);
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
    ASSERT_NO_FATAL_FAILURE(Start(worker.Endpoint(), [&] { return worker.PluginInstance(m_endpoint); }));
    ASSERT_TRUE(worker.WaitForPlugin());
    const auto outcome = worker.Execute(Invocation(R"({"value":9})"));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutorSuccess>(outcome.value).result, R"({"echo":{"value":9}})");
    EXPECT_EQ(worker.PluginInstance(m_endpoint), m_instanceId);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_EQ(worker.PluginCount(), 1U);
    m_process.SignalStop();
    EXPECT_EQ(m_process.Wait(std::chrono::seconds(3)), 0);
}

TEST_F(ModelProcessTest, FormalCstrModelReturnsPublicFailureThroughHttp)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveErrorCstr", "cstr"));
    ModelWorker worker;
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(Start(worker.Endpoint(), [&] { return worker.PluginInstance(m_endpoint); }));
    ASSERT_TRUE(worker.WaitForPlugin());
    const auto outcome = worker.Execute(Invocation("{}"));
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(outcome.message, "返回值 17");
    EXPECT_FALSE(std::get<ExecutionFailure>(outcome.value).externalCode);
    EXPECT_TRUE(std::get<ExecutionFailure>(outcome.value).diagnostics.empty());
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
    options.projection.dbPath = m_root / "worker-runtime.db";
    options.payloadDirectory = m_root / "worker-inputs";
    options.controlEndpoint = master.Endpoint();
    options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    options.registration.heartbeatInterval = std::chrono::milliseconds(20);
    PlatformApp worker(options);
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(Start(options.rpcEndpoint, [&] { return master.PluginInstance(m_endpoint); }));
    ASSERT_TRUE(master.WaitForPlugin());
    master.CloseProjection();
    const auto outcome = master.Execute(Invocation(R"({"value":23})"));
    ASSERT_TRUE(outcome.IsSucceeded()) << outcome.message;
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).resultData, R"({"echo":{"value":23}})");
    const auto& receipt = std::get<ExecutionSuccess>(outcome.value).receipt;
    ASSERT_FALSE(receipt.pluginInstanceId.empty());
    if (!receipt.pluginInstanceId.empty()) {
        EXPECT_EQ(receipt.target.version, "1.5");
        EXPECT_EQ(receipt.pluginInstanceId, m_instanceId);
    }
    auto different = Invocation("{}");
    different.assignment.selection.release.version += "+other";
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
    options.projection.dbPath = m_root / "worker-runtime.db";
    options.payloadDirectory = m_root / "worker-inputs";
    options.controlEndpoint = master.Endpoint();
    options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    PlatformApp worker(options);
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(Start(options.rpcEndpoint, [&] { return master.PluginInstance(m_endpoint); }));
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
    ASSERT_NO_FATAL_FAILURE(Register("SolveSleepStringRef", "string_ref", 1024, 0));
    ModelMaster master(m_root / "runtime.db");
    ASSERT_TRUE(master.Start());
    PlatformOptions options;

    options.role = PlatformRole::kExecution;
    options.projection.dbPath = m_root / "worker-runtime.db";
    options.payloadDirectory = m_root / "worker-inputs";
    options.controlEndpoint = master.Endpoint();
    options.rpcEndpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
    PlatformApp worker(options);
    ASSERT_TRUE(worker.Start());
    ASSERT_NO_FATAL_FAILURE(Start(options.rpcEndpoint, [&] { return master.PluginInstance(m_endpoint); }));
    ASSERT_TRUE(master.WaitForPlugin());
    auto invocation = Invocation(R"({"sleep_ms":250})");
    invocation.deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(40);
    const auto timeout = master.Execute(dcp::test::CloneInvocation(invocation));
    EXPECT_EQ(timeout.Code(), ExecutionCode::kTimeout);
    EXPECT_TRUE(timeout.ExecutionMayContinue());
    const auto busy = master.Execute(Invocation(R"({"sleep_ms":1})"));
    EXPECT_EQ(busy.Code(), ExecutionCode::kUnavailable) << busy.message;
    const auto drainDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    const auto drained = [&] {
        const auto states = worker.ExecutionStates();
        return std::all_of(states.begin(), states.end(), [](const auto& state) {
            return state.phase == execution_contract::ExecutionPhase::kDrained;
        });
    };
    while (!drained() && std::chrono::steady_clock::now() < drainDeadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(drained());
    const auto resumed = master.Execute(Invocation(R"({"sleep_ms":1})"));
    EXPECT_TRUE(resumed.IsSucceeded()) << resumed.message;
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
TEST_F(ModelProcessTest, StringRefConfiguredSuccessCodeReturnsRawResultThroughHttp)
{
    const bool expectedFailure = false;
    CheckHttpAbi("SolveNonzeroSuccessStringRef", "string_ref", expectedFailure, 200);
}
TEST_F(ModelProcessTest, CstrConfiguredSuccessCodeReturnsRawResultThroughHttp)
{
    const bool expectedFailure = false;
    CheckHttpAbi("SolveNonzeroSuccessCstr", "cstr", expectedFailure, 200);
}
TEST_F(ModelProcessTest, ConfiguredSuccessCodeStillRetainsFailureCodeAndDiagnosticThroughHttp)
{
    const bool expectedFailure = true;
    CheckHttpAbi("SolveErrorCstr", "cstr", expectedFailure, 200);
}
TEST_F(ModelProcessTest, CstrErrorReturnsOnlyPublicFailureThroughHttp)
{
    CheckHttpAbi("SolveErrorCstr", "cstr", true);
}

TEST_F(ModelProcessTest, StructuredModelErrorMessageSurvivesFormalHttpPath)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveDetailedErrorCstr", "cstr"));
    ASSERT_NO_FATAL_FAILURE(Start());
    const auto outcome = Execute(Invocation(R"({"error_code":999,"error_message":"水深必须大于零"})"), m_instanceId);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(outcome.message, "返回值 17, 错误码 999, 错误信息: 水深必须大于零");
}

TEST_F(ModelProcessTest, LongStructuredModelErrorMessageRemainsBoundedThroughHttp)
{
    ASSERT_NO_FATAL_FAILURE(Register("SolveDetailedErrorStringRef", "string_ref", 8192));
    ASSERT_NO_FATAL_FAILURE(Start());
    const auto input = nlohmann::json{{"error_message", std::string(5000, 'x')}}.dump();
    const auto outcome = Execute(Invocation(input), m_instanceId);
    EXPECT_EQ(outcome.Code(), ExecutionCode::kExecutionFailed);
    EXPECT_EQ(outcome.message.size(), 4096U);
    EXPECT_EQ(outcome.message.find("返回值 17, 错误信息: "), 0U);
}

}  // namespace
}  // namespace dcp::plugin

/**
 * @file ModelHostWorkerRegistrationTest.cpp
 * @brief ModelHost 进程（PluginRuntime）接入真实 Worker 注册入口的集成测试
 */

#include <cerrno>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <optional>
#include <signal.h>
#include <spawn.h>
#include <sqlite3.h>
#include <string>
#include <thread>
#include <vector>

#include <brpc/server.h>
#include <gtest/gtest.h>
#include <sys/wait.h>
#include <unistd.h>

#include "Identity/Uuid.h"
#include "Plugin/PluginRegistrationV2Rpc.h"
#include "Plugin/PluginDirectory.h"
#include "Plugin/PluginClient.h"
#include "Plugin/PluginService.h"
#include "PortUtils.h"
#include "../../support/AsyncExecution.h"

namespace dcp {
namespace {

#ifndef DCP_MODEL_HOST_PATH
#error "DCP_MODEL_HOST_PATH must be defined by CMake"
#endif

#ifndef DCP_TEST_ALGO_SO_PATH
#error "DCP_TEST_ALGO_SO_PATH must be defined by CMake"
#endif

/**
 * @class ScopedChildProcess
 * @brief 管理测试启动的 ModelHost 子进程
 */
class ScopedChildProcess
{
public:
    /** @brief 创建尚未启动子进程的守卫。 */
    ScopedChildProcess() = default;

    /** @brief 析构时确保子进程退出并被回收。 */
    ~ScopedChildProcess() { Stop(); }

    ScopedChildProcess(const ScopedChildProcess&) = delete;
    ScopedChildProcess& operator=(const ScopedChildProcess&) = delete;

    /**
     * @brief 启动指定程序
     * @param arguments argv，首项必须是可执行文件路径
     * @return 启动成功时返回 true
     */
    bool Start(std::vector<std::string> arguments)
    {
        if (arguments.empty() || m_processId > 0) {
            return false;
        }
        std::vector<char*> rawArguments;
        rawArguments.reserve(arguments.size() + 1);
        for (std::string& argument : arguments) {
            rawArguments.push_back(argument.data());
        }
        rawArguments.push_back(nullptr);
        return posix_spawn(&m_processId, rawArguments.front(), nullptr, nullptr, rawArguments.data(), environ) == 0;
    }

    void SignalStop() { EXPECT_EQ(0, kill(m_processId, SIGTERM)); }

    std::optional<int> WaitForExit(std::chrono::seconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            int status = 0;
            if (waitpid(m_processId, &status, WNOHANG) == m_processId) {
                m_processId = -1;
                return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return std::nullopt;
    }

    /** @brief 请求子进程优雅退出，超时后强制终止。 */
    void Stop()
    {
        if (m_processId <= 0) {
            return;
        }
        if (kill(m_processId, SIGTERM) != 0) {
            waitpid(m_processId, nullptr, WNOHANG);
            m_processId = -1;
            return;
        }

        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < deadline) {
            const pid_t waitResult = waitpid(m_processId, nullptr, WNOHANG);
            if (waitResult == m_processId) {
                m_processId = -1;
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        kill(m_processId, SIGKILL);
        waitpid(m_processId, nullptr, 0);
        m_processId = -1;
    }

private:
    pid_t m_processId = -1;
};

/**
 * @class WorkerRegistrationServer
 * @brief 在动态回环端口暴露真实 Worker 注册服务
 */
class WorkerRegistrationServer
{
public:
    /**
     * @brief 创建注册服务
     * @param directory Worker 实时目录
     */
    explicit WorkerRegistrationServer(PluginDirectory* directory)
        : m_directory(directory),
          m_client(MakeClientOptions()),
          m_service(MakeServiceOptions(), *m_directory,
                    [&](worker::PluginTarget target, std::string payload, execution_contract::ExecutionDone done) {
                        m_client.CalculateAsync(std::move(target), std::move(payload), std::move(done));
                    }),
          m_registrationV2Rpc(m_service, [this](const std::string& endpoint) { return m_client.Probe(endpoint); })
    {
    }

    /** @brief 析构时停止 Worker 注册服务。 */
    ~WorkerRegistrationServer() { Stop(); }

    WorkerRegistrationServer(const WorkerRegistrationServer&) = delete;
    WorkerRegistrationServer& operator=(const WorkerRegistrationServer&) = delete;

    /**
     * @brief 启动 Worker 注册服务
     * @return 启动成功时返回 true
     */
    bool Start()
    {
        if (m_server.AddService(&m_registrationV2Rpc, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            ADD_FAILURE() << "添加 v2 注册服务失败";
            return false;
        }
        brpc::ServerOptions serverOptions;
        serverOptions.idle_timeout_sec = -1;
        m_port = dcp::test::AllocateAvailablePort();
        if (m_port <= 0) {
            ADD_FAILURE() << "分配 Worker 注册端口失败: " << std::strerror(errno);
            return false;
        }
        const bool started = m_server.Start(m_port, &serverOptions) == 0;
        if (!started) {
            ADD_FAILURE() << "启动 Worker 注册服务失败";
            return false;
        }
        return true;
    }

    /** @brief 停止 Worker 注册服务。 */
    void Stop()
    {
        if (m_server.IsRunning()) {
            m_server.Stop(0);
            m_server.Join();
        }
    }

    /**
     * @brief 获取 Worker 注册端点
     * @return 回环地址与实际监听端口
     */
    std::string Endpoint() const { return "127.0.0.1:" + std::to_string(m_port); }

    /**
     * @brief 显式注销指定实例（in-process 确定性清理）
     *
     * 停止子进程后直接调用，避免依赖心跳超时的时序竞态。
     * @return 注销成功或实例已不存在时返回 true
     */
    bool RemoveRuntime(const std::string& instanceId)
    {
        const auto instance = m_directory->Find(instanceId);
        if (!instance.has_value()) {
            return true;
        }
        return m_service
            .Remove({instance->rpcEndpoint, instance->instanceId}, worker::PluginRemovalReason::kWorkerStopping)
            .has_value();
    }

private:
    static PluginClientOptions MakeClientOptions()
    {
        PluginClientOptions options;
        options.probeTimeout = std::chrono::milliseconds(100);
        return options;
    }

    static PluginServiceOptions MakeServiceOptions()
    {
        PluginServiceOptions options;
        options.expirySweepInterval = std::chrono::milliseconds(60000);
        return options;
    }

    PluginDirectory* m_directory;
    PluginClient m_client;
    PluginService m_service;
    PluginRegistrationV2Rpc m_registrationV2Rpc;
    brpc::Server m_server;
    int m_port = -1;
};

/**
 * @brief 在限定时间内轮询条件
 * @tparam TPredicate 无参数条件函数类型
 * @param predicate 条件函数
 * @param timeout 最大等待时间
 * @return 条件在截止前成立时返回 true
 */
template <typename TPredicate>
bool WaitUntil(TPredicate predicate, std::chrono::milliseconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        if (predicate()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return predicate();
}

/**
 * @class ModelHostWorkerRegistrationTest
 * @brief 创建真实模型包和权威数据库的集成测试夹具
 */
class ModelHostWorkerRegistrationTest : public ::testing::Test
{
protected:
    /** @brief 创建临时模型包和 plugin.db。 */
    void SetUp() override
    {
        m_temporaryDirectory = std::filesystem::temp_directory_path() /
                               ("dcp-model-host-worker-" + std::to_string(static_cast<long long>(getpid())));
        std::filesystem::remove_all(m_temporaryDirectory);
        m_modelDirectory = m_temporaryDirectory / "model";
        std::filesystem::create_directories(m_modelDirectory / "lib");
        std::filesystem::copy_file(DCP_TEST_ALGO_SO_PATH, m_modelDirectory / "lib" / "libtest_algo.so");
        WriteModelInfo();
        CreatePluginDatabase();
        m_configPath = m_temporaryDirectory / "dcp.yaml";
        std::ofstream configFile(m_configPath);
        ASSERT_TRUE(configFile.is_open());
        configFile << "plugin:\n  heartbeat_interval_ms: 30\n";
    }

    /** @brief 删除测试临时目录。 */
    void TearDown() override
    {
        std::error_code removeError;
        std::filesystem::remove_all(m_temporaryDirectory, removeError);
    }

    /** @brief 写入使用 string_ref 调用约定的模型元数据。 */
    void WriteModelInfo()
    {
        std::ofstream modelInfoFile(m_modelDirectory / "model_info.json");
        ASSERT_TRUE(modelInfoFile.is_open());
        modelInfoFile << R"({
            "name":"known_model",
            "model_version":"V1.5",
            "version":"V1.1",
            "function_type":"PROPOGATION",
            "theory":["RAYS"],
            "institution":"研究所",
            "operating_system":"KYLIN",
            "dynamic_link_lib_name":"libtest_algo.so",
            "calc_function_name":"SolveTestStringRef",
            "calc_func_signature":"string_ref",
            "function":["PROPOGATION_TL"]
        })";
    }

    /** @brief 创建包含 plugin_id=7 的权威插件数据库。 */
    void CreatePluginDatabase()
    {
        m_databasePath = m_temporaryDirectory / "plugin.db";
        sqlite3* database = nullptr;
        ASSERT_EQ(sqlite3_open(m_databasePath.c_str(), &database), SQLITE_OK);
        constexpr const char* kDatabaseSql =
            "CREATE TABLE plugin("
            "type TEXT,subtype TEXT,id INTEGER,name TEXT,"
            "package_version TEXT,enabled INTEGER,PRIMARY KEY(type,subtype,id));"
            "PRAGMA user_version=5;"
            "INSERT INTO plugin VALUES('model','',7,'known_model','1.5',1);";
        char* errorMessage = nullptr;
        const int executeResult = sqlite3_exec(database, kDatabaseSql, nullptr, nullptr, &errorMessage);
        EXPECT_EQ(executeResult, SQLITE_OK) << (errorMessage == nullptr ? "" : errorMessage);
        sqlite3_free(errorMessage);
        EXPECT_EQ(sqlite3_close(database), SQLITE_OK);
    }

    void VerifyHungProcessExit(bool host)
    {
        std::filesystem::copy_file(DCP_TEST_BLOCKING_SO, m_modelDirectory / "lib" / "libblocking.so");
        if (host) {
            std::ofstream manifest(m_modelDirectory / "plugin.yaml");
            manifest << "name: known_model\ndisplay_name: 测试挂死插件\nplugin_version: '1.5'\nprotocol_version: 3\n"
                        "library: lib/libblocking.so\nalgorithms: [blocking]\ndefault_timeout_ms: 500\n";
            sqlite3* database = nullptr;
            ASSERT_EQ(SQLITE_OK, sqlite3_open(m_databasePath.c_str(), &database));
            ASSERT_EQ(SQLITE_OK, sqlite3_exec(database, "UPDATE plugin SET type='host'", nullptr, nullptr, nullptr));
            sqlite3_close(database);
            std::ofstream config(m_configPath);
            config << "plugin:\n  package_dir: " << m_modelDirectory.string()
                   << "\n  db_path: " << m_databasePath.string() << "\n  shutdown_timeout_ms: 150\n";
        } else {
            std::ifstream source(m_modelDirectory / "model_info.json");
            std::string manifest((std::istreambuf_iterator<char>(source)), {});
            manifest.replace(manifest.find("libtest_algo.so"), std::string("libtest_algo.so").size(), "libblocking.so");
            manifest.replace(manifest.find("SolveTestStringRef"), std::string("SolveTestStringRef").size(),
                             "SolveBlocking");
            std::ofstream(m_modelDirectory / "model_info.json") << manifest;
        }
        const std::string endpoint = "127.0.0.1:" + std::to_string(test::AllocateAvailablePort());
        std::vector<std::string> arguments;
        if (host) {
            // 实例 YAML 驱动正式 PluginHost 入口。
            std::ofstream config(m_configPath, std::ios::app);
            config << "  listen_endpoint: " << endpoint << "\n  advertise_endpoint: " << endpoint << "\n";
            config.close();
            arguments = {DCP_PLUGIN_HOST_PATH, "--config=" + m_configPath.string()};
        } else {
            arguments = {DCP_MODEL_HOST_PATH,
                         "--model_dir=" + m_modelDirectory.string(),
                         "--plugin_db=" + m_databasePath.string(),
                         "--rpc=" + endpoint,
                         "--advertise=" + endpoint,
                         "--config=" + m_configPath.string()};
        }
        ScopedChildProcess process;
        ASSERT_TRUE(process.Start(arguments));
        PluginClientOptions clientOptions;
        clientOptions.probeTimeout = std::chrono::milliseconds(100);
        clientOptions.rpcTimeoutMs = 8000;
        PluginClient client(clientOptions);
        PluginProbeResult probe;
        ASSERT_TRUE(WaitUntil(
            [&] {
                probe = client.Probe(endpoint);
                return probe.transportSucceeded && probe.message.empty();
            },
            std::chrono::seconds(3)));
        const worker::PluginTarget target{probe.instanceId, endpoint};
        const auto marker = m_temporaryDirectory / "entered";
        const std::string payload = "{\"marker\":\"" + marker.string() + "\"}";
        auto running = std::async(std::launch::async, [&] { return test::Calculate(client, target, payload); });
        const bool entered = WaitUntil([&] { return std::filesystem::exists(marker); }, std::chrono::seconds(2));
        EXPECT_TRUE(entered);
        auto queued = std::async(std::launch::async, [&] { return test::Calculate(client, target, payload); });
        const auto start = std::chrono::steady_clock::now();
        if (!host) {
            process.SignalStop();
        }
        const auto exitCode = process.WaitForExit(std::chrono::seconds(7));
        EXPECT_EQ(std::optional<int>(2), exitCode);
        if (!host && exitCode) {
            EXPECT_GE(std::chrono::steady_clock::now() - start, std::chrono::milliseconds(4800));
        }
        EXPECT_NE(execution_contract::ExecutionCode::kSucceeded, running.get().Code());
        EXPECT_NE(execution_contract::ExecutionCode::kSucceeded, queued.get().Code());
        ASSERT_TRUE(exitCode.has_value());
        ASSERT_TRUE(process.Start(arguments));
        ASSERT_TRUE(WaitUntil(
            [&] {
                const auto restarted = client.Probe(endpoint);
                return restarted.transportSucceeded && restarted.message.empty() &&
                       restarted.instanceId != target.instanceId;
            },
            std::chrono::seconds(3)));
        process.SignalStop();
        EXPECT_EQ(std::optional<int>(0), process.WaitForExit(std::chrono::seconds(2)));
    }

    std::filesystem::path m_temporaryDirectory;
    std::filesystem::path m_modelDirectory;
    std::filesystem::path m_databasePath;
    std::filesystem::path m_configPath;
};

TEST_F(ModelHostWorkerRegistrationTest, HungModelExitsAtDefaultShutdownDeadlineAndRestartsWithNewIdentity)
{
    VerifyHungProcessExit(false);
}

TEST_F(ModelHostWorkerRegistrationTest, FaultedPluginHostExitsNonzeroAndRestartsWithNewIdentity)
{
    VerifyHungProcessExit(true);
}

TEST_F(ModelHostWorkerRegistrationTest, StartKnownModelRegistersThroughWorker)
{
    PluginDirectoryOptions directoryOptions;
    directoryOptions.heartbeatTimeout = std::chrono::milliseconds(100);
    PluginDirectory runtimeDirectory(std::move(directoryOptions));
    WorkerRegistrationServer workerServer(&runtimeDirectory);
    ASSERT_TRUE(workerServer.Start());

    const int modelHostPort = dcp::test::AllocateAvailablePort();
    ASSERT_GT(modelHostPort, 0);
    const std::string modelHostEndpoint = "127.0.0.1:" + std::to_string(modelHostPort);
    ScopedChildProcess modelHostProcess;
    ASSERT_TRUE(modelHostProcess.Start({DCP_MODEL_HOST_PATH, "--model_dir=" + m_modelDirectory.string(),
                                        "--plugin_db=" + m_databasePath.string(), "--rpc=" + modelHostEndpoint,
                                        "--advertise=" + modelHostEndpoint, "--register_to=" + workerServer.Endpoint(),
                                        "--config=" + m_configPath.string()}));

    ASSERT_TRUE(WaitUntil(
        [&runtimeDirectory]() {
            const auto projection = runtimeDirectory.Capture();
            return projection.plugins.size() == 1U && projection.plugins.front().identity.name == "known_model";
        },
        std::chrono::seconds(5)));
    const std::optional<worker::PluginTarget> target =
        runtimeDirectory.Select(*execution_contract::RouteKey::Parse("model/7"));
    ASSERT_TRUE(target.has_value());
    EXPECT_EQ(target->rpcEndpoint, modelHostEndpoint);

    const std::optional<worker::PluginInstance> instance = runtimeDirectory.Find(target->instanceId);
    ASSERT_TRUE(instance.has_value());
    EXPECT_EQ(PluginDirectory::BuildRouteKey(instance->identity), "model/7");
    EXPECT_EQ(instance->identity.key.id, 7);
    EXPECT_TRUE(IsValidUuid(instance->instanceId));
    EXPECT_EQ(instance->rpcEndpoint, modelHostEndpoint);
    EXPECT_EQ(instance->identity.key.type, worker::PluginKind::kModel);
    EXPECT_EQ(instance->identity.name, "known_model");

    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    EXPECT_EQ(runtimeDirectory.Count(), 1U);

    modelHostProcess.Stop();
    // 停进程后显式淘汰，确定性清空 directory，避免依赖心跳超时的时序竞态
    EXPECT_TRUE(workerServer.RemoveRuntime(instance->instanceId));
    EXPECT_EQ(0U, runtimeDirectory.Count());
}

}  // namespace
}  // namespace dcp

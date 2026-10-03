#include <array>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <utility>

#include <arpa/inet.h>
#include <gtest/gtest.h>
#include <netinet/in.h>
#include <sqlite3.h>
#include <sys/socket.h>
#include <unistd.h>

#include "App/StandaloneApp.h"
#include "App/StandaloneConfig.h"

namespace dcp {
namespace {
const std::string kMasterYaml =
    "master:\n  job_registry:\n    result_retention_ms: 1000\n"
    "  result_store:\n    directory: /tmp/dcp-standalone-config-results\n";

std::array<int, 3> PickFreePorts()
{
    std::array<int, 3> sockets{-1, -1, -1};
    std::array<int, 3> ports{};
    for (std::size_t index = 0; index < sockets.size(); ++index) {
        sockets[index] = ::socket(AF_INET, SOCK_STREAM, 0);
        if (sockets[index] < 0) {
            break;
        }
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = 0;
        socklen_t addressLength = sizeof(address);
        if (::bind(sockets[index], reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 ||
            ::getsockname(sockets[index], reinterpret_cast<sockaddr*>(&address), &addressLength) != 0) {
            break;
        }
        ports[index] = ntohs(address.sin_port);
    }
    for (const int socketFd : sockets) {
        if (socketFd >= 0) {
            ::close(socketFd);
        }
    }
    if (ports[0] == 0 || ports[1] == 0 || ports[2] == 0) {
        throw std::runtime_error("无法为 Standalone 测试分配端口");
    }
    return ports;
}

int ReadRuntimeReady(const std::filesystem::path& databasePath)
{
    sqlite3* database = nullptr;
    if (sqlite3_open_v2(databasePath.string().c_str(), &database, SQLITE_OPEN_READONLY, nullptr) != SQLITE_OK) {
        if (database != nullptr) {
            sqlite3_close(database);
        }
        return -1;
    }

    sqlite3_stmt* statement = nullptr;
    int ready = -1;
    if (sqlite3_prepare_v2(database, "SELECT ready FROM runtime_meta WHERE singleton=1;", -1, &statement, nullptr) ==
            SQLITE_OK &&
        sqlite3_step(statement) == SQLITE_ROW) {
        ready = sqlite3_column_int(statement, 0);
    }
    sqlite3_finalize(statement);
    sqlite3_close(database);
    return ready;
}

TEST(StandaloneConfigTest, BuildsFormalMasterWorkerCompositionOptions)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_standalone_config_test.yaml";
    {
        std::ofstream output(path);
        output << kMasterYaml
               << "standalone:\n"
                  "  port: 8080\n"
                  "  worker_control_port: 8081\n"
                  "  worker_endpoint: 127.0.0.1:8082\n"
                  "  worker_max_concurrency: 8\n"
                  "  runtime_db:\n"
                  "    path: /tmp/standalone-runtime.db\n";
    }
    const StandaloneProcessConfig config = LoadStandaloneProcessConfig(path);
    EXPECT_EQ(8080, config.appOptions.port);
    EXPECT_EQ(8081, config.appOptions.workerControlPort);
    EXPECT_EQ("127.0.0.1:8082", config.appOptions.workerEndpoint);
    EXPECT_EQ(8, config.appOptions.workerMaxConcurrency);
    EXPECT_EQ("/tmp/standalone-runtime.db", config.appOptions.pluginRuntimeDatabasePath);
    std::filesystem::remove(path);
}

TEST(StandaloneConfigTest, UsesAppDefaultsWhenFieldsAreMissing)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_standalone_config_defaults_test.yaml";
    {
        std::ofstream output(path);
        output << kMasterYaml;
    }

    const StandaloneProcessConfig config = LoadStandaloneProcessConfig(path);
    const StandaloneApp::Options directOptions;
    EXPECT_EQ(directOptions.port, config.appOptions.port);
    EXPECT_EQ(directOptions.workerControlPort, config.appOptions.workerControlPort);
    EXPECT_EQ(directOptions.workerEndpoint, config.appOptions.workerEndpoint);
    EXPECT_EQ(directOptions.pluginRuntimeDatabasePath, config.appOptions.pluginRuntimeDatabasePath);
    EXPECT_EQ(directOptions.pluginHeartbeatTimeoutMs, config.appOptions.pluginHeartbeatTimeoutMs);
    EXPECT_EQ(15000, config.appOptions.pluginHeartbeatTimeoutMs);
    std::filesystem::remove(path);
}

TEST(StandaloneConfigTest, RejectsDynamicOrConflictingEndpoints)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_standalone_invalid_endpoint_test.yaml";
    {
        std::ofstream output(path);
        output << kMasterYaml << "standalone:\n  worker_endpoint: 127.0.0.1:0\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << kMasterYaml << "standalone:\n  port: 8800\n  worker_control_port: 8800\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << kMasterYaml << "standalone:\n  worker_endpoint: 10.0.0.2:8720\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << kMasterYaml << "standalone:\n  port: 8800\n  worker_endpoint: 127.0.0.1:8800\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << kMasterYaml << "standalone:\n  worker_control_port: 8801\n  worker_endpoint: 127.0.0.1:8801\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(StandaloneConfigTest, DirectOptionsRejectDynamicPortsBeforeStarting)
{
    StandaloneApp::Options options;
    options.port = 0;
    StandaloneApp app(std::move(options));
    EXPECT_FALSE(app.Start());
    app.Stop();
}

TEST(StandaloneConfigTest, RejectsYamlTypeError)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_standalone_config_type_test.yaml";
    {
        std::ofstream output(path);
        output << kMasterYaml << "standalone:\n  port: invalid\n";
    }
    EXPECT_THROW(LoadStandaloneProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(StandaloneConfigTest, FailureAfterMasterStartRollsBackAndStopIsIdempotent)
{
    const auto databasePath = std::filesystem::temp_directory_path() / "dcp_standalone_start_rollback.db";
    const auto ports = PickFreePorts();
    StandaloneApp::Options options;
    options.port = ports[0];
    options.workerControlPort = ports[1];
    options.workerEndpoint = "127.0.0.1:" + std::to_string(ports[2]);
    options.pluginRuntimeDatabasePath = databasePath.string();
    options.masterConfig.jobRegistry.resultRetention = std::chrono::seconds(1);
    options.masterConfig.resultStore.directory = databasePath.string() + ".results";
    options.failAfterMasterStart = []() { return true; };

    StandaloneApp app(options);
    EXPECT_FALSE(app.Start());
    EXPECT_EQ(0, ReadRuntimeReady(databasePath));
    app.Stop();
    app.Stop();
    std::filesystem::remove(databasePath);
    std::filesystem::remove_all(options.masterConfig.resultStore.directory);
}

}  // namespace
}  // namespace dcp

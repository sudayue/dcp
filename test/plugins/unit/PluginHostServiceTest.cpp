/**
 * @file PluginHostServiceTest.cpp
 * @brief 插件宿主服务层测试：通过 HostExecutor 加载 demo_model 插件验证 RPC 行为
 */

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>

#include <brpc/controller.h>
#include <gtest/gtest.h>
#include <sqlite3.h>

#include "PluginHostService.h"
#include "plugins/Host/Executor/HostExecutor.h"
#include "plugins/Identity/PluginIdentityResolver.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

namespace fs = std::filesystem;

class PluginHostServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_tempDir = fs::temp_directory_path() / "dcp_plugin_host_service_test";
        fs::create_directories(m_tempDir);
        m_dbPath = m_tempDir / "plugin.db";
        CreateDatabase();

        dcp::plugin::PluginIdentityResolver resolver(m_dbPath.string());
        std::string error;
        auto executor = dcp::plugin::HostExecutor::Load(DCP_TEST_HOST_PLUGIN_DIR, &resolver, error);
        ASSERT_NE(executor, nullptr) << error;
        m_service = std::make_unique<PluginHostService>(std::move(executor), "test-instance");
    }

    void TearDown() override { fs::remove_all(m_tempDir); }

    void CreateDatabase()
    {
        sqlite3* database = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(m_dbPath.string().c_str(), &database));
        sqlite3_exec(database, "PRAGMA foreign_keys = ON;", nullptr, nullptr, nullptr);
        sqlite3_exec(database,
                     "CREATE TABLE plugin_info ("
                     "  plugin_id INTEGER PRIMARY KEY AUTOINCREMENT CHECK (plugin_id > 0),"
                     "  type TEXT NOT NULL CHECK (type IN ('model', 'host')),"
                     "  name TEXT NOT NULL CHECK (length(trim(name)) > 0),"
                     "  version TEXT NOT NULL CHECK (length(trim(version)) > 0),"
                     "  enabled INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0, 1)),"
                     "  created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),"
                     "  updated_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ', 'now')),"
                     "  UNIQUE (type, name, version)"
                     ");",
                     nullptr, nullptr, nullptr);
        sqlite3_exec(database,
                     "CREATE TABLE model_info ("
                     "  plugin_id INTEGER PRIMARY KEY,"
                     "  function_type TEXT NOT NULL CHECK (length(trim(function_type)) > 0),"
                     "  theory TEXT NOT NULL DEFAULT '',"
                     "  institution TEXT NOT NULL DEFAULT '',"
                     "  operating_system TEXT NOT NULL DEFAULT '',"
                     "  FOREIGN KEY (plugin_id) REFERENCES plugin_info(plugin_id) ON DELETE CASCADE"
                     ");",
                     nullptr, nullptr, nullptr);
        sqlite3_exec(database,
                     "INSERT INTO plugin_info(plugin_id, type, name, version, enabled) "
                     "VALUES (1001, 'host', 'demo_model', '1.0', 1);",
                     nullptr, nullptr, nullptr);
        sqlite3_exec(database, "PRAGMA user_version = 3;", nullptr, nullptr, nullptr);
        sqlite3_close(database);
    }

    template <typename TPredicate>
    bool WaitUntil(TPredicate predicate, std::chrono::milliseconds timeout)
    {
        const auto deadline = std::chrono::steady_clock::now() + timeout;
        while (std::chrono::steady_clock::now() < deadline) {
            if (predicate()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return predicate();
    }

    fs::path m_tempDir;
    fs::path m_dbPath;
    std::unique_ptr<PluginHostService> m_service;
};

TEST_F(PluginHostServiceTest, HandshakeUsesCurrentProtocolVersion)
{
    dcp::plugin::v1::PluginHandshakeRequest currentRequest;
    currentRequest.set_protocol_version(kPluginProtocolVersion);
    dcp::plugin::v1::PluginHandshakeResponse currentResponse;
    m_service->Handshake(nullptr, &currentRequest, &currentResponse, nullptr);
    EXPECT_EQ(currentResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_EQ(currentResponse.protocol_version(), kPluginProtocolVersion);
    EXPECT_EQ(currentResponse.route_key(), "host/1001");
    EXPECT_EQ(currentResponse.instance_id(), "test-instance");

    dcp::plugin::v1::PluginHandshakeRequest oldRequest;
    oldRequest.set_protocol_version(kPluginProtocolVersion - 1);
    dcp::plugin::v1::PluginHandshakeResponse oldResponse;
    m_service->Handshake(nullptr, &oldRequest, &oldResponse, nullptr);
    EXPECT_EQ(oldResponse.status().code(), dcp::v1::OPERATION_CODE_NOT_SUPPORTED);
}

TEST_F(PluginHostServiceTest, CalculateExecutionSucceedsWithMatchingInstance)
{
    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_route_key("host/1001");
    request.set_instance_id("test-instance");
    request.set_payload_json(R"({"freq":[100]})");
    dcp::plugin::v1::CalculateExecutionResponse response;
    m_service->CalculateExecution(nullptr, &request, &response, nullptr);

    ASSERT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
    ASSERT_TRUE(response.has_result());
}

TEST_F(PluginHostServiceTest, RejectsExecutionForDifferentInstance)
{
    dcp::plugin::v1::CalculateExecutionRequest request;
    request.set_route_key("host/1001");
    request.set_instance_id("wrong-instance");
    request.set_payload_json(R"({"freq":[100]})");
    dcp::plugin::v1::CalculateExecutionResponse response;
    m_service->CalculateExecution(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_NOT_FOUND);
}

TEST_F(PluginHostServiceTest, HealthCheckReturnsOk)
{
    dcp::plugin::v1::PluginHealthCheckRequest request;
    dcp::plugin::v1::PluginHealthCheckResponse response;
    m_service->HealthCheck(nullptr, &request, &response, nullptr);
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_OK);
}

TEST_F(PluginHostServiceTest, StartsAndQueriesExecutionWithMatchingInstanceId)
{
    dcp::plugin::v1::StartExecutionRequest startRequest;
    startRequest.set_job_id("job-1");
    startRequest.set_route_key("host/1001");
    startRequest.set_instance_id("test-instance");
    startRequest.set_payload_json(R"({"freq":[100]})");
    dcp::plugin::v1::StartExecutionResponse startResponse;
    brpc::Controller startController;
    m_service->StartExecution(&startController, &startRequest, &startResponse, nullptr);
    EXPECT_FALSE(startController.Failed());
    ASSERT_EQ(startResponse.status().code(), dcp::v1::OPERATION_CODE_OK);

    dcp::plugin::v1::GetExecutionRequest getRequest;
    getRequest.set_job_id("job-1");
    getRequest.set_route_key("host/1001");
    getRequest.set_instance_id("test-instance");
    ASSERT_TRUE(WaitUntil(
        [&]() {
            dcp::plugin::v1::GetExecutionResponse getResponse;
            brpc::Controller getController;
            m_service->GetExecution(&getController, &getRequest, &getResponse, nullptr);
            return !getController.Failed() && getResponse.state() == dcp::plugin::v1::EXECUTION_STATE_SUCCEEDED;
        },
        std::chrono::seconds(2)));
}

TEST_F(PluginHostServiceTest, RejectsStartExecutionForDifferentInstance)
{
    dcp::plugin::v1::StartExecutionRequest request;
    request.set_job_id("job-2");
    request.set_route_key("host/1001");
    request.set_instance_id("old-instance");
    request.set_payload_json("{}");
    dcp::plugin::v1::StartExecutionResponse response;
    brpc::Controller controller;
    m_service->StartExecution(&controller, &request, &response, nullptr);

    EXPECT_FALSE(controller.Failed());
    EXPECT_EQ(response.status().code(), dcp::v1::OPERATION_CODE_NOT_FOUND);
}

}  // namespace
}  // namespace dcp

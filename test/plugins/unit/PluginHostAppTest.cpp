/**
 * @file PluginHostAppTest.cpp
 * @brief PluginHostApp 生命周期与回滚测试
 */

#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include <brpc/server.h>
#include <gtest/gtest.h>
#include <sqlite3.h>

#include "plugins/Host/App/PluginHostApp.h"

namespace dcp {
namespace {

namespace fs = std::filesystem;

#ifndef DCP_TEST_HOST_PLUGIN_DIR
#define DCP_TEST_HOST_PLUGIN_DIR "."
#endif

std::string FreeEndpoint()
{
    brpc::Server server;
    EXPECT_EQ(0, server.Start("127.0.0.1:0", nullptr));
    const std::string endpoint = "127.0.0.1:" + std::to_string(server.listen_address().port);
    server.Stop(0);
    server.Join();
    return endpoint;
}

class PluginHostAppTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        root = fs::temp_directory_path() / "dcp_plugin_host_app_test";
        fs::create_directories(root);
        dbPath = root / "plugin.db";
        sqlite3* db = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(dbPath.string().c_str(), &db));
        ASSERT_EQ(SQLITE_OK, sqlite3_exec(db,
                                          "CREATE TABLE plugin("
                                          "type TEXT,subtype TEXT,id INTEGER,name TEXT,"
                                          "package_version TEXT,enabled INTEGER,PRIMARY KEY(type,subtype,id));"
                                          "INSERT INTO plugin VALUES('host','',1001,'demo_model','1.0',1);"
                                          "PRAGMA user_version=5;",
                                          nullptr, nullptr, nullptr));
        sqlite3_close(db);
    }

    void TearDown() override { fs::remove_all(root); }

    PluginHostAppOptions Options(const std::string& endpoint) const
    {
        PluginHostAppOptions options;
        options.process.packageDir = DCP_TEST_HOST_PLUGIN_DIR;
        options.process.pluginDbPath = dbPath.string();
        options.process.listenEndpoint = endpoint;
        options.process.advertiseEndpoint = endpoint;
        return options;
    }

    fs::path root;
    fs::path dbPath;
};

TEST_F(PluginHostAppTest, RejectsDynamicEndpointBeforeLoading)
{
    PluginHostApp app(Options("127.0.0.1:0"));
    EXPECT_FALSE(app.Start());
    app.Stop();
}

TEST_F(PluginHostAppTest, ListenerFailureRollsBackAndCanRetry)
{
    const std::string endpoint = FreeEndpoint();
    brpc::Server occupied;
    ASSERT_EQ(0, occupied.Start(endpoint.c_str(), nullptr));

    PluginHostApp app(Options(endpoint));
    EXPECT_FALSE(app.Start());
    occupied.Stop(0);
    occupied.Join();

    EXPECT_TRUE(app.Start());
    app.Stop();
    app.Stop();
}

TEST_F(PluginHostAppTest, StopWithoutStartIsSafe)
{
    PluginHostApp app(Options(FreeEndpoint()));
    app.Stop();
    app.Stop();
}

TEST_F(PluginHostAppTest, ConcurrentStartAndStopAreSerialized)
{
    PluginHostApp app(Options(FreeEndpoint()));
    std::vector<int> started(4, 0);
    std::vector<std::thread> starters;
    for (std::size_t index = 0; index < started.size(); ++index) {
        starters.emplace_back([&app, &started, index]() { started[index] = app.Start(); });
    }
    for (auto& thread : starters) {
        thread.join();
    }
    for (int result : started) {
        EXPECT_TRUE(result);
    }

    std::vector<std::thread> stoppers;
    for (int index = 0; index < 4; ++index) {
        stoppers.emplace_back([&app]() { app.Stop(); });
    }
    for (auto& thread : stoppers) {
        thread.join();
    }
    EXPECT_TRUE(app.Start());
    app.Stop();
}

}  // namespace
}  // namespace dcp

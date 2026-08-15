/**
 * @file ModelHostAppTest.cpp
 * @brief ModelHostApp 生命周期与回滚测试
 */

#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include <brpc/server.h>
#include <gtest/gtest.h>
#include <sqlite3.h>

#include "plugins/Model/App/ModelHostApp.h"

namespace dcp {
namespace {

namespace fs = std::filesystem;

#ifndef DCP_TEST_ALGO_SO_PATH
#define DCP_TEST_ALGO_SO_PATH "libtest_algo.so"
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

class ModelHostAppTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        root = fs::temp_directory_path() / "dcp_model_host_app_test";
        modelDir = root / "model";
        fs::create_directories(modelDir / "lib");
        fs::copy_file(DCP_TEST_ALGO_SO_PATH, modelDir / "lib/libtest_algo.so", fs::copy_options::overwrite_existing);
        std::ofstream info(modelDir / "model_info.json");
        info << R"({
          "name":"test_model","model_version":"V1.5","version":"V1.1",
          "function_type":"PROPOGATION","theory":["RAYS"],"institution":"研究所",
          "operating_system":"KYLIN","dynamic_link_lib_name":"libtest_algo.so",
          "calc_function_name":"SolveTestStringRef","calc_func_signature":"string_ref",
          "function":["PROPOGATION_TL"]
        })";
        info.close();

        dbPath = root / "plugin.db";
        sqlite3* db = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open(dbPath.string().c_str(), &db));
        ASSERT_EQ(SQLITE_OK, sqlite3_exec(db,
                                          "CREATE TABLE plugin("
                                          "type TEXT,subtype TEXT,id INTEGER,name TEXT,"
                                          "package_version TEXT,enabled INTEGER,PRIMARY KEY(type,subtype,id));"
                                          "INSERT INTO plugin VALUES('model','',7,'test_model','1.5',1);"
                                          "PRAGMA user_version=5;",
                                          nullptr, nullptr, nullptr));
        sqlite3_close(db);
    }

    void TearDown() override { fs::remove_all(root); }

    ModelHostAppOptions Options(const std::string& endpoint) const
    {
        ModelHostAppOptions options;
        options.process.packageDir = modelDir.string();
        options.process.pluginDbPath = dbPath.string();
        options.process.listenEndpoint = endpoint;
        options.process.advertiseEndpoint = endpoint;
        return options;
    }

    fs::path root;
    fs::path modelDir;
    fs::path dbPath;
};

TEST_F(ModelHostAppTest, RejectsDynamicEndpointBeforeLoading)
{
    ModelHostApp app(Options("127.0.0.1:0"));
    EXPECT_FALSE(app.Start());
    app.Stop();
}

TEST_F(ModelHostAppTest, ListenerFailureRollsBackAndCanRetry)
{
    const std::string endpoint = FreeEndpoint();
    brpc::Server occupied;
    ASSERT_EQ(0, occupied.Start(endpoint.c_str(), nullptr));

    ModelHostApp app(Options(endpoint));
    EXPECT_FALSE(app.Start());
    occupied.Stop(0);
    occupied.Join();

    EXPECT_TRUE(app.Start());
    app.Stop();
    app.Stop();
}

TEST_F(ModelHostAppTest, StopWithoutStartIsSafe)
{
    ModelHostApp app(Options(FreeEndpoint()));
    app.Stop();
    app.Stop();
}

TEST_F(ModelHostAppTest, ConcurrentStartAndStopAreSerialized)
{
    ModelHostApp app(Options(FreeEndpoint()));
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

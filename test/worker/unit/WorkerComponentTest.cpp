/**
 * @file WorkerComponentTest.cpp
 * @brief WorkerComponent 单元测试
 *
 * 验证模型 B 下插件自注册到 WorkerComponent 后的执行路由：
 * - 通过 PluginRegService 注册一个 fake 插件（含 Handshake 验证）
 * - WorkerComponent 按 plugin_id / catalog id 路由到 fake 插件执行
 */

#include <gtest/gtest.h>

#include <brpc/server.h>
#include <google/protobuf/stubs/callback.h>

#include "plugins/PluginConstants.h"
#include "plugin_registry.pb.h"
#include "plugin_runtime.pb.h"
#include "PluginManager/PluginRegService.h"
#include "WorkerComponent.h"
#include <cstdio>

namespace dcp {
namespace {

// 模拟插件进程提供的 PluginRuntimeService
class FakePluginRuntimeService : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController* /*cntl*/, const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        // 回填请求的协议版本，通过 PluginRegService::VerifyPlugin 的版本一致性校验
        response->set_code(0);
        response->set_message("ok");
        response->set_protocol_version(request->protocol_version());
    }

    void Execute(google::protobuf::RpcController* /*cntl*/, const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard guard(done);
        lastRequest.CopyFrom(*request);

        response->set_code(0);
        response->set_message("executed");
        response->mutable_result()->set_result("fake-result");
    }

    dcp::plugin::v1::PluginExecuteRequest lastRequest;
};

class WorkerComponentTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_pluginService = std::make_unique<FakePluginRuntimeService>();
        m_pluginServer = std::make_unique<brpc::Server>();
        ASSERT_EQ(0, m_pluginServer->AddService(m_pluginService.get(), brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions opts;
        opts.idle_timeout_sec = -1;
        ASSERT_EQ(0, m_pluginServer->Start("127.0.0.1:0", &opts));
        m_pluginPort = m_pluginServer->listen_address().port;

        m_workerComponent = std::make_unique<WorkerComponent>();
    }

    void TearDown() override
    {
        m_workerComponent.reset();
        m_pluginServer->Stop(0);
        m_pluginServer->Join();
        m_pluginServer.reset();
        m_pluginService.reset();
    }

    bool RegisterPlugin(const std::string& pluginId, int id, const std::vector<std::string>& functions)
    {
        dcp::worker::v1::RegisterModelRequest req;
        req.set_plugin_id(pluginId);
        req.set_port(m_pluginPort);
        req.set_id(id);
        req.set_model_info("{}");
        for (const auto& f : functions) {
            req.add_functions(f);
        }

        dcp::worker::v1::RegisterModelResponse resp;
        google::protobuf::Closure* done = google::protobuf::NewCallback([]() {});
        m_workerComponent->GetRegService()->RegisterModel(nullptr, &req, &resp, done);
        return resp.code() == 0;
    }

    std::unique_ptr<FakePluginRuntimeService> m_pluginService;
    std::unique_ptr<brpc::Server> m_pluginServer;
    int m_pluginPort = 0;
    std::unique_ptr<WorkerComponent> m_workerComponent;
};

TEST_F(WorkerComponentTest, RegisterAndExecuteByPluginId)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"my-func"}));

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_plugin_id("abc123def456");
    req.set_algorithm("my-func");
    req.set_payload_json(R"({"key":"value"})");
    req.set_request_id("job-1");

    dcp::plugin::v1::PluginExecuteResponse resp;
    ASSERT_TRUE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), 0);
    EXPECT_EQ(resp.result().result(), "fake-result");
    EXPECT_EQ(m_pluginService->lastRequest.plugin_id(), "abc123def456");
    EXPECT_EQ(m_pluginService->lastRequest.algorithm(), "my-func");
    EXPECT_EQ(m_pluginService->lastRequest.request_id(), "job-1");
}

TEST_F(WorkerComponentTest, RegisterAndExecuteByCatalogId)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ 42, {"my-func"}));

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_id(42);
    req.set_algorithm("my-func");
    req.set_payload_json("{}");

    dcp::plugin::v1::PluginExecuteResponse resp;
    ASSERT_TRUE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), 0);
    EXPECT_EQ(m_pluginService->lastRequest.plugin_id(), "abc123def456");
}

TEST_F(WorkerComponentTest, ExecuteUnknownPluginIdFails)
{
    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_plugin_id("not-registered");
    req.set_algorithm("my-func");
    req.set_payload_json("{}");

    dcp::plugin::v1::PluginExecuteResponse resp;
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), kPluginErrorUnknownAlgorithm);
}

TEST_F(WorkerComponentTest, ExecuteWithoutRouteTargetFailsEvenWhenCatalogZeroExists)
{
    ASSERT_TRUE(RegisterPlugin("catalog-zero-plugin", 0, {"my-func"}));

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_algorithm("my-func");
    req.set_payload_json("{}");

    dcp::plugin::v1::PluginExecuteResponse resp;
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), kPluginErrorMissingParam);
}

TEST_F(WorkerComponentTest, ListAlgorithmsAfterRegister)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"func-a", "func-b"}));

    auto algorithms = m_workerComponent->ListAlgorithms();
    EXPECT_EQ(algorithms.size(), 2u);
}

// 层 1：同 pluginId 同 port 重复注册应幂等成功，不破坏既有路由
TEST_F(WorkerComponentTest, ReRegisterSamePortIsIdempotent)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"my-func"}));
    EXPECT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"my-func"}));
    EXPECT_EQ(1u, m_workerComponent->GetPluginCount());

    // 幂等重注册后仍可正常执行
    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_plugin_id("abc123def456");
    req.set_algorithm("my-func");
    req.set_payload_json("{}");
    dcp::plugin::v1::PluginExecuteResponse resp;
    ASSERT_TRUE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), 0);
}

// 层 2：插件进程死亡后执行应失败并惰性清除死路由，再次执行报 unknown
TEST_F(WorkerComponentTest, ExecuteEvictsDeadPluginRoute)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"my-func"}));
    ASSERT_EQ(1u, m_workerComponent->GetPluginCount());

    // 模拟插件进程崩溃：停掉插件 RPC Server
    m_pluginServer->Stop(0);
    m_pluginServer->Join();

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_plugin_id("abc123def456");
    req.set_algorithm("my-func");
    req.set_payload_json("{}");
    dcp::plugin::v1::PluginExecuteResponse resp;
    // 执行应失败（传输错误）并惰性驱逐该插件路由
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), kPluginErrorTransportError);
    EXPECT_EQ(0u, m_workerComponent->GetPluginCount());

    // 死路由已清除，再次执行报 unknown algorithm
    dcp::plugin::v1::PluginExecuteResponse resp2;
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp2));
    EXPECT_EQ(resp2.code(), kPluginErrorUnknownAlgorithm);
}

// ========== SQLite 持久化测试 ==========

TEST_F(WorkerComponentTest, PluginsInfoFromSqlite)
{
    // 初始化 SQLite 并绑定 persist 回调（模拟 WorkerApp / StandaloneApp 行为）
    ASSERT_TRUE(m_workerComponent->InitDatabase());
    m_workerComponent->GetRegService()->SetPersistCallback(
        [this](const std::string& pluginId, int port, const std::string& version, int catalogId,
               const std::string& modelInfo, const std::vector<std::string>& algorithms, const std::string& type) {
            m_workerComponent->SavePlugin(pluginId, port, version, catalogId, modelInfo, algorithms, type);
        });

    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ 42, {"func-a", "func-b"}));

    auto plugins = m_workerComponent->GetPluginsInfo();
    ASSERT_EQ(1u, plugins.size());
    EXPECT_EQ("abc123def456", plugins[0].plugin_id());
    EXPECT_EQ(42, plugins[0].catalog_id());
    EXPECT_EQ("{}", plugins[0].model_info());
    EXPECT_EQ(2, plugins[0].algorithms_size());
    EXPECT_EQ("func-a", plugins[0].algorithms(0));
    EXPECT_EQ("func-b", plugins[0].algorithms(1));

    // 清理测试产生的 SQLite 文件
    m_workerComponent.reset();
    std::remove("data/plugins.db");
}

TEST_F(WorkerComponentTest, DeletePluginRemovesFromSqlite)
{
    ASSERT_TRUE(m_workerComponent->InitDatabase());
    m_workerComponent->GetRegService()->SetPersistCallback(
        [this](const std::string& pluginId, int port, const std::string& version, int catalogId,
               const std::string& modelInfo, const std::vector<std::string>& algorithms, const std::string& type) {
            m_workerComponent->SavePlugin(pluginId, port, version, catalogId, modelInfo, algorithms, type);
        });

    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"my-func"}));
    ASSERT_EQ(1u, m_workerComponent->GetPluginsInfo().size());

    // 直接从 SQLite 删除（UnregisterModel / EvictPlugin 路径）
    m_workerComponent->DeletePlugin("abc123def456");
    EXPECT_EQ(0u, m_workerComponent->GetPluginsInfo().size());

    m_workerComponent.reset();
    std::remove("data/plugins.db");
}

}  // namespace
}  // namespace dcp

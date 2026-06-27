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

#include "plugin/PluginConstants.h"
#include "plugin_registry.pb.h"
#include "plugin_runtime.pb.h"
#include "PluginRegService.h"
#include "WorkerComponent.h"

namespace dcp {
namespace {

// 模拟插件进程提供的 PluginRuntimeService
class FakePluginRuntimeService : public dcp::plugin::v1::PluginRuntimeService {
public:
    void Handshake(google::protobuf::RpcController* /*cntl*/,
                   const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response,
                   google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        // 回填请求的协议版本，通过 PluginRegService::VerifyPlugin 的版本一致性校验
        response->set_code(0);
        response->set_message("ok");
        response->set_protocol_version(request->protocol_version());
    }

    void Execute(google::protobuf::RpcController* /*cntl*/,
                 const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response,
                 google::protobuf::Closure* done) override {
        brpc::ClosureGuard guard(done);
        lastRequest.CopyFrom(*request);

        response->set_code(0);
        response->set_message("executed");
        response->mutable_result()->set_result("fake-result");
    }

    dcp::plugin::v1::PluginExecuteRequest lastRequest;
};

class WorkerComponentTest : public ::testing::Test {
protected:
    void SetUp() override {
        m_pluginService = std::make_unique<FakePluginRuntimeService>();
        m_pluginServer = std::make_unique<brpc::Server>();
        ASSERT_EQ(0, m_pluginServer->AddService(m_pluginService.get(), brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions opts;
        opts.idle_timeout_sec = -1;
        ASSERT_EQ(0, m_pluginServer->Start("127.0.0.1:0", &opts));
        m_pluginPort = m_pluginServer->listen_address().port;

        m_workerComponent = std::make_unique<WorkerComponent>();
    }

    void TearDown() override {
        m_workerComponent.reset();
        m_pluginServer->Stop(0);
        m_pluginServer->Join();
        m_pluginServer.reset();
        m_pluginService.reset();
    }

    bool RegisterPlugin(const std::string& pluginId, int id, const std::vector<std::string>& functions) {
        dcp::worker::v1::RegisterModelRequest req;
        req.set_plugin_id(pluginId);
        req.set_port(m_pluginPort);
        req.set_id(id);
        req.set_model_info("{}");
        for (const auto& f : functions) {
            req.add_functions(f);
        }

        dcp::worker::v1::RegisterModelResponse resp;
        google::protobuf::Closure* done =
            google::protobuf::NewCallback([]() {});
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
    // id = -1 表示未指定，路由走 plugin_id 分支（与 MasterServiceImpl::ResolvePluginId 约定一致）
    req.set_id(-1);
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
    req.set_id(-1);
    req.set_plugin_id("not-registered");
    req.set_algorithm("my-func");
    req.set_payload_json("{}");

    dcp::plugin::v1::PluginExecuteResponse resp;
    EXPECT_FALSE(m_workerComponent->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), kPluginErrorUnknownAlgorithm);
}

TEST_F(WorkerComponentTest, ListAlgorithmsAfterRegister)
{
    ASSERT_TRUE(RegisterPlugin("abc123def456", /*id*/ -1, {"func-a", "func-b"}));

    auto algorithms = m_workerComponent->ListAlgorithms();
    EXPECT_EQ(algorithms.size(), 2u);
}

}  // namespace
}  // namespace dcp

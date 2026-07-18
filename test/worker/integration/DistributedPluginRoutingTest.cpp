#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>

#include "Scheduler/RemoteJobExecutor.h"
#include "PluginManager/PluginRegService.h"
#include "Service/WorkerServiceImpl.h"
#include "Base/Uuid.h"
#include "WorkerComponent.h"
#include "operation_status.pb.h"
#include "plugin_registration.pb.h"
#include "plugin_runtime.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

/**
 * @brief 提供可辨识结果的测试插件运行时
 */
class IdentifiedPluginService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    IdentifiedPluginService(std::string pluginId, std::string result)
        : m_pluginId(std::move(pluginId)), m_result(std::move(result))
    {
    }

    void Handshake(google::protobuf::RpcController* /*controller*/,
                   const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_code(0);
        response->set_protocol_version(request->protocol_version());
        response->set_plugin_id(m_pluginId);
        response->set_plugin_version(request->expected_plugin_version());
        response->set_instance_id(request->expected_instance_id());
        response->set_metadata_digest(request->expected_metadata_digest());
        response->mutable_algorithms()->CopyFrom(request->expected_algorithms());
    }

    void Execute(google::protobuf::RpcController* /*controller*/,
                 const dcp::plugin::v1::PluginExecuteRequest* /*request*/,
                 dcp::plugin::v1::PluginExecuteResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_code(0);
        response->set_message("执行成功");
        (*response->mutable_result()->mutable_result()->mutable_fields())["value"].set_string_value(m_result);
    }

    void HealthCheck(google::protobuf::RpcController* /*controller*/,
                     const dcp::plugin::v1::PluginHealthCheckRequest* /*request*/,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_code(0);
    }

private:
    std::string m_pluginId;
    std::string m_result;
};

/**
 * @brief 管理测试插件 brpc Server 生命周期
 */
class PluginServer final
{
public:
    PluginServer(std::string pluginId, std::string result) : m_service(std::move(pluginId), std::move(result)) {}

    ~PluginServer()
    {
        m_server.Stop(0);
        m_server.Join();
    }

    bool Start()
    {
        if (m_server.AddService(&m_service, brpc::SERVER_DOESNT_OWN_SERVICE) != 0) {
            return false;
        }
        brpc::ServerOptions options;
        options.idle_timeout_sec = -1;
        return m_server.Start("127.0.0.1:0", &options) == 0;
    }

    int GetPort() const { return m_server.listen_address().port; }

private:
    IdentifiedPluginService m_service;
    brpc::Server m_server;
};

/**
 * @brief 向 Worker 注册测试插件
 */
bool RegisterPlugin(WorkerComponent& workerComponent, const std::string& pluginId, int port, int catalogId)
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key(catalogId >= 0 ? "model/" + std::to_string(catalogId) : pluginId);
    request.set_plugin_id(pluginId);
    request.set_instance_id(GenerateUuidV4());
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(port));
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("digest-" + pluginId);
    auto* compatibilityMetadata = request.mutable_compatibility_metadata();
    compatibilityMetadata->set_catalog_id(catalogId);
    if (catalogId >= 0) {
        compatibilityMetadata->set_plugin_type("model");
        compatibilityMetadata->set_model_info("{}");
    } else {
        compatibilityMetadata->set_plugin_type("host");
    }
    compatibilityMetadata->add_algorithms("calculate");

    dcp::worker::v1::RegisterPluginResponse response;
    workerComponent.GetRegService()->RegisterPlugin(nullptr, &request, &response, nullptr);
    return response.status().code() == dcp::v1::OPERATION_CODE_OK;
}

TEST(DistributedPluginRoutingTest, ExplicitPluginIdIsNotOverriddenByDefaultCatalogId)
{
    constexpr const char* kCatalogZeroPluginId = "catalog-zero-plugin";
    constexpr const char* kRequestedPluginId = "requested-plugin";

    PluginServer catalogZeroPlugin(kCatalogZeroPluginId, "catalog-zero-result");
    PluginServer requestedPlugin(kRequestedPluginId, "requested-result");
    ASSERT_TRUE(catalogZeroPlugin.Start());
    ASSERT_TRUE(requestedPlugin.Start());

    WorkerComponent workerComponent;
    ASSERT_TRUE(RegisterPlugin(workerComponent, kCatalogZeroPluginId, catalogZeroPlugin.GetPort(), 0));
    ASSERT_TRUE(RegisterPlugin(workerComponent, kRequestedPluginId, requestedPlugin.GetPort(), -1));

    WorkerServiceImpl workerService(&workerComponent);
    brpc::Server workerServer;
    ASSERT_EQ(workerServer.AddService(&workerService, brpc::SERVER_DOESNT_OWN_SERVICE), 0);
    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;
    ASSERT_EQ(workerServer.Start("127.0.0.1:0", &serverOptions), 0);

    brpc::Channel workerChannel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "baidu_std";
    ASSERT_EQ(workerChannel.Init(workerServer.listen_address(), &channelOptions), 0);

    RemoteJobExecutor executor(
        [&workerChannel](const std::string&, const std::vector<std::string>&) -> std::optional<RemoteWorkerTarget> {
            return RemoteWorkerTarget{"127.0.0.1", &workerChannel};
        },
        0);
    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_plugin_id(kRequestedPluginId);
    request.set_request_id("route-regression-job");
    request.set_algorithm("calculate");
    request.set_payload_json("{}");

    dcp::plugin::v1::PluginExecuteResponse response;
    ASSERT_TRUE(executor.Execute(&request, &response));
    ASSERT_EQ(response.code(), 0);
    EXPECT_EQ(response.result().result().fields().at("value").string_value(), "requested-result");

    workerServer.Stop(0);
    workerServer.Join();
}

TEST(DistributedPluginRoutingTest, SnapshotMismatchRetriesOnDifferentWorker)
{
    constexpr const char* kRequestedPluginId = "affinity-plugin";
    PluginServer requestedPlugin(kRequestedPluginId, "affinity-result");
    ASSERT_TRUE(requestedPlugin.Start());

    WorkerComponent staleWorkerComponent;
    WorkerComponent currentWorkerComponent;
    ASSERT_TRUE(RegisterPlugin(currentWorkerComponent, kRequestedPluginId, requestedPlugin.GetPort(), 9));

    WorkerServiceImpl staleWorkerService(&staleWorkerComponent);
    WorkerServiceImpl currentWorkerService(&currentWorkerComponent);
    brpc::Server staleWorkerServer;
    brpc::Server currentWorkerServer;
    ASSERT_EQ(0, staleWorkerServer.AddService(&staleWorkerService, brpc::SERVER_DOESNT_OWN_SERVICE));
    ASSERT_EQ(0, currentWorkerServer.AddService(&currentWorkerService, brpc::SERVER_DOESNT_OWN_SERVICE));
    brpc::ServerOptions serverOptions;
    serverOptions.idle_timeout_sec = -1;
    ASSERT_EQ(0, staleWorkerServer.Start("127.0.0.1:0", &serverOptions));
    ASSERT_EQ(0, currentWorkerServer.Start("127.0.0.1:0", &serverOptions));

    brpc::Channel staleWorkerChannel;
    brpc::Channel currentWorkerChannel;
    brpc::ChannelOptions channelOptions;
    channelOptions.protocol = "baidu_std";
    ASSERT_EQ(0, staleWorkerChannel.Init(staleWorkerServer.listen_address(), &channelOptions));
    ASSERT_EQ(0, currentWorkerChannel.Init(currentWorkerServer.listen_address(), &channelOptions));

    RemoteJobExecutor executor(
        [&staleWorkerChannel, &currentWorkerChannel](
            const std::string& pluginId,
            const std::vector<std::string>& excludedEndpoints) -> std::optional<RemoteWorkerTarget> {
            if (pluginId != "affinity-plugin") {
                return std::nullopt;
            }
            if (excludedEndpoints.empty()) {
                return RemoteWorkerTarget{"stale-worker", &staleWorkerChannel};
            }
            return RemoteWorkerTarget{"current-worker", &currentWorkerChannel};
        },
        1);

    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_plugin_id(kRequestedPluginId);
    request.set_request_id("affinity-retry-job");
    request.set_algorithm("calculate");
    request.set_payload_json("{}");
    dcp::plugin::v1::PluginExecuteResponse response;

    ASSERT_TRUE(executor.Execute(&request, &response));
    ASSERT_EQ(0, response.code());
    EXPECT_EQ("affinity-result", response.result().result().fields().at("value").string_value());

    staleWorkerServer.Stop(0);
    staleWorkerServer.Join();
    currentWorkerServer.Stop(0);
    currentWorkerServer.Join();
}

}  // namespace
}  // namespace dcp

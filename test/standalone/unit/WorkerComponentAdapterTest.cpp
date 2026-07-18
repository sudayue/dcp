#include <memory>
#include <string>
#include <vector>

#include <brpc/closure_guard.h>
#include <brpc/server.h>
#include <gtest/gtest.h>
#include <google/protobuf/stubs/callback.h>

#include "Adapter/WorkerComponentAdapter.h"
#include "PluginManager/PluginRegService.h"
#include "PortUtils.h"
#include "Uuid/Uuid.h"
#include "WorkerComponent.h"
#include "operation_status.pb.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

class AdapterPluginRuntimeService final : public dcp::plugin::v1::PluginRuntimeService
{
public:
    void Handshake(google::protobuf::RpcController* /*controller*/,
                   const dcp::plugin::v1::PluginHandshakeRequest* request,
                   dcp::plugin::v1::PluginHandshakeResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_code(0);
        response->set_protocol_version(request->protocol_version());
        response->set_plugin_id(request->expected_plugin_id());
        response->set_plugin_version(request->expected_plugin_version());
        response->set_instance_id(request->expected_instance_id());
        response->set_metadata_digest(request->expected_metadata_digest());
        response->mutable_algorithms()->CopyFrom(request->expected_algorithms());
    }

    void Execute(google::protobuf::RpcController* /*controller*/, const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        lastRequest.CopyFrom(*request);
        response->set_code(0);
        response->set_message("ok");
    }

    void HealthCheck(google::protobuf::RpcController* /*controller*/,
                     const dcp::plugin::v1::PluginHealthCheckRequest* /*request*/,
                     dcp::plugin::v1::PluginHealthCheckResponse* response, google::protobuf::Closure* done) override
    {
        brpc::ClosureGuard doneGuard(done);
        response->set_code(0);
    }

    dcp::plugin::v1::PluginExecuteRequest lastRequest;
};

class WorkerComponentAdapterTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        ASSERT_EQ(0, m_pluginServer.AddService(&m_pluginService, brpc::SERVER_DOESNT_OWN_SERVICE));
        brpc::ServerOptions options;
        options.idle_timeout_sec = -1;
        m_pluginPort = test::AllocateAvailablePort();
        ASSERT_GT(m_pluginPort, 0);
        ASSERT_EQ(0, m_pluginServer.Start(m_pluginPort, &options));
        m_workerComponent = std::make_shared<WorkerComponent>();
        m_workerComponent->GetRegService()->SetPersistCallback(
            [this](const std::string&, int, const std::string&, int, const std::string&,
                   const std::vector<std::string>&,
                   const std::string& pluginType) { m_persistedPluginType = pluginType; });
    }

    void TearDown() override
    {
        m_workerComponent.reset();
        m_pluginServer.Stop(0);
        m_pluginServer.Join();
    }

    void RegisterPlugin(const std::string& pluginId, const std::string& pluginType, int modelId,
                        const std::vector<std::string>& algorithms)
    {
        dcp::worker::v1::RegisterPluginRequest request;
        request.set_route_key(modelId >= 0 ? "model/" + std::to_string(modelId) : pluginId);
        request.set_plugin_id(pluginId);
        request.set_instance_id(GenerateUuidV4());
        request.set_rpc_endpoint("127.0.0.1:" + std::to_string(m_pluginPort));
        request.set_protocol_version(kPluginProtocolVersion);
        request.set_plugin_version("1.0");
        request.set_metadata_digest("digest-" + pluginId);
        auto* compatibilityMetadata = request.mutable_compatibility_metadata();
        compatibilityMetadata->set_plugin_type(pluginType);
        compatibilityMetadata->set_catalog_id(modelId);
        if (modelId >= 0) {
            compatibilityMetadata->set_model_info(R"({"name":"model-a"})");
        }
        for (const auto& algorithm : algorithms) {
            compatibilityMetadata->add_algorithms(algorithm);
        }

        dcp::worker::v1::RegisterPluginResponse response;
        google::protobuf::Closure* done = google::protobuf::NewCallback([]() {});
        m_workerComponent->GetRegService()->RegisterPlugin(nullptr, &request, &response, done);
        ASSERT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code()) << response.status().message();
    }

    AdapterPluginRuntimeService m_pluginService;
    brpc::Server m_pluginServer;
    int m_pluginPort = 0;
    std::shared_ptr<WorkerComponent> m_workerComponent;
    std::string m_persistedPluginType;
};

TEST_F(WorkerComponentAdapterTest, EmptyWorkerHasNoAlgorithmsOrModels)
{
    WorkerComponentAdapter adapter(m_workerComponent);

    EXPECT_TRUE(adapter.ListAlgorithms().empty());
    EXPECT_TRUE(adapter.ListModels().empty());
    EXPECT_EQ(adapter.ResolveModel(7).status, ModelLookupStatus::kNotFound);
}

TEST_F(WorkerComponentAdapterTest, MapsHostAvailabilityAndModelManagerIndexSeparately)
{
    RegisterPlugin("host-plugin", "host", -1, {"host-algorithm", "shared-algorithm"});
    RegisterPlugin("model-plugin", "model", 17, {"model-algorithm", "shared-algorithm"});
    WorkerComponentAdapter adapter(m_workerComponent);

    const auto algorithms = adapter.ListAlgorithms();
    ASSERT_EQ(3U, algorithms.size());
    EXPECT_EQ("host-algorithm", algorithms[0].name);
    EXPECT_EQ(1, algorithms[0].workerCount);
    EXPECT_EQ("model-algorithm", algorithms[1].name);
    EXPECT_EQ(1, algorithms[1].workerCount);
    EXPECT_EQ("shared-algorithm", algorithms[2].name);
    EXPECT_EQ(1, algorithms[2].workerCount);

    const ModelLookupResult lookup = adapter.ResolveModel(17);
    EXPECT_EQ(ModelLookupStatus::kResolved, lookup.status);
    EXPECT_EQ("model-plugin", lookup.pluginId);
    const auto models = adapter.ListModels();
    ASSERT_EQ(1U, models.size());
    EXPECT_EQ(17, models[0].modelId);
    EXPECT_EQ("model-plugin", models[0].pluginId);
    EXPECT_EQ(R"({"name":"model-a"})", models[0].modelInfoJson);
}

TEST_F(WorkerComponentAdapterTest, ExecutesPluginIdThroughWorkerComponent)
{
    RegisterPlugin("host-plugin", "host", -1, {"host-algorithm"});
    WorkerComponentAdapter adapter(m_workerComponent);
    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_plugin_id("host-plugin");
    request.set_algorithm("host-algorithm");
    request.set_request_id("adapter-job");
    dcp::plugin::v1::PluginExecuteResponse response;

    EXPECT_TRUE(adapter.Execute(&request, &response));
    EXPECT_EQ(0, response.code());
    EXPECT_EQ("host-plugin", m_pluginService.lastRequest.plugin_id());
    EXPECT_EQ("adapter-job", m_pluginService.lastRequest.request_id());
}

TEST_F(WorkerComponentAdapterTest, MissingCompatibilityTypeIsRejected)
{
    dcp::worker::v1::RegisterPluginRequest request;
    request.set_route_key("model/23");
    request.set_plugin_id("model-without-type");
    request.set_instance_id(GenerateUuidV4());
    request.set_rpc_endpoint("127.0.0.1:" + std::to_string(m_pluginPort));
    request.set_protocol_version(kPluginProtocolVersion);
    request.set_plugin_version("1.0");
    request.set_metadata_digest("digest-model-without-type");
    request.mutable_compatibility_metadata()->set_catalog_id(23);
    request.mutable_compatibility_metadata()->set_model_info(R"({"name":"model-a"})");
    request.mutable_compatibility_metadata()->add_algorithms("legacy-algorithm");

    dcp::worker::v1::RegisterPluginResponse response;
    m_workerComponent->GetRegService()->RegisterPlugin(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
    EXPECT_TRUE(m_persistedPluginType.empty());
    WorkerComponentAdapter adapter(m_workerComponent);
    EXPECT_EQ(ModelLookupStatus::kNotFound, adapter.ResolveModel(23).status);
}

TEST_F(WorkerComponentAdapterTest, ExecutionPortRejectsModelIdRoute)
{
    WorkerComponentAdapter adapter(m_workerComponent);
    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_id(7);
    dcp::plugin::v1::PluginExecuteResponse response;

    EXPECT_FALSE(adapter.Execute(&request, &response));
    EXPECT_EQ(response.code(), kPluginErrorMissingParam);
}

}  // namespace
}  // namespace dcp

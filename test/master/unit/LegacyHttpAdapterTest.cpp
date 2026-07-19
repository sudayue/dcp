#include <string>

#include <brpc/controller.h>
#include <gtest/gtest.h>

#include "Gateway/LegacyHttpAdapter.h"
#include "Scheduler/LegacyRouteResolver.h"

namespace dcp {
namespace {

dcp::v1::PluginInfo MakePlugin(const std::string& pluginId, int catalogId, const std::string& algorithm)
{
    dcp::v1::PluginInfo plugin;
    plugin.set_plugin_id(pluginId);
    plugin.set_catalog_id(catalogId);
    plugin.set_plugin_type("model");
    plugin.set_model_info("{}");
    plugin.add_algorithms(algorithm);
    return plugin;
}

WorkerPluginSnapshot MakeSnapshot(const std::string& endpoint, const std::string& instanceId, std::uint64_t revision,
                                  const dcp::v1::PluginInfo& plugin, const std::string& routeKey)
{
    WorkerPluginSnapshot snapshot;
    snapshot.endpoint = endpoint;
    snapshot.workerInstanceId = instanceId;
    snapshot.revision = revision;
    snapshot.supportedRouteKeys.push_back(routeKey);
    snapshot.maxTasks = 4;
    snapshot.compatibilityPlugins.push_back(plugin);
    dcp::v1::LegacyPluginRoute legacyRoute;
    legacyRoute.set_plugin_id(plugin.plugin_id());
    legacyRoute.set_route_key(routeKey);
    snapshot.legacyPluginRoutes.push_back(std::move(legacyRoute));
    return snapshot;
}

/** @brief 装配一个已注册 plugin-a -> model/1 的兼容解析环境 */
class LegacyHttpAdapterTest : public ::testing::Test
{
protected:
    WorkerDirectory directory;
    LegacyRouteResolver resolver;
    LegacyHttpAdapter adapter;

    LegacyHttpAdapterTest() : directory(), resolver(&directory), adapter(&resolver)
    {
        directory.RegisterWorker("worker-a", "instance-a");
        resolver.ApplySnapshotWithCompat(
            MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a"), "model/1"));
    }
};

TEST_F(LegacyHttpAdapterTest, RpcWithCatalogIdResolvesToModelRoute)
{
    dcp::v1::JobRequest request;
    request.set_id(7);
    request.set_input_payload(R"({"k":1})");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(nullptr, request);
    EXPECT_TRUE(result.ok);
    EXPECT_EQ("model/7", result.routeKey);
    EXPECT_EQ(R"({"k":1})", result.payloadJson);
}

TEST_F(LegacyHttpAdapterTest, RpcWithPluginIdResolvesViaLegacyMap)
{
    dcp::v1::JobRequest request;
    request.set_plugin_id("plugin-a");
    request.set_input_payload("{}");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(nullptr, request);
    EXPECT_TRUE(result.ok);
    EXPECT_EQ("model/1", result.routeKey);
    EXPECT_EQ("{}", result.payloadJson);
}

TEST_F(LegacyHttpAdapterTest, RpcWithUnknownPluginIdReturnsNotFound)
{
    dcp::v1::JobRequest request;
    request.set_plugin_id("missing");
    request.set_input_payload("{}");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(nullptr, request);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(LegacyRouteError::kNotFound, result.error);
}

TEST_F(LegacyHttpAdapterTest, RpcWithMissingRouteTargetReturnsInvalidArgument)
{
    dcp::v1::JobRequest request;
    request.set_input_payload("{}");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(nullptr, request);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(LegacyRouteError::kInvalidArgument, result.error);
}

TEST_F(LegacyHttpAdapterTest, AmbiguousPluginIdReturnsConflict)
{
    WorkerDirectory directory;
    LegacyRouteResolver resolver(&directory);
    LegacyHttpAdapter adapter(&resolver);
    directory.RegisterWorker("worker-a", "instance-a");
    directory.RegisterWorker("worker-b", "instance-b");
    ASSERT_TRUE(resolver
                    .ApplySnapshotWithCompat(
                        MakeSnapshot("worker-a", "instance-a", 1, MakePlugin("plugin-a", 1, "a"), "model/1"))
                    .IsAccepted());
    ASSERT_TRUE(resolver
                    .ApplySnapshotWithCompat(
                        MakeSnapshot("worker-b", "instance-b", 1, MakePlugin("plugin-a", 2, "a"), "model/2"))
                    .IsAccepted());

    dcp::v1::JobRequest request;
    request.set_plugin_id("plugin-a");
    request.set_input_payload("{}");
    const LegacyRouteResolution result = adapter.TryResolveLegacy(nullptr, request);
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(LegacyRouteError::kConflict, result.error);
}

TEST_F(LegacyHttpAdapterTest, HttpEnvelopeWithCatalogIdResolves)
{
    brpc::Controller controller;
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.request_attachment().append(R"({"input_payload":{},"id":7})");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(&controller, {});
    EXPECT_TRUE(result.ok);
    EXPECT_EQ("model/7", result.routeKey);
    EXPECT_EQ("{}", result.payloadJson);
}

TEST_F(LegacyHttpAdapterTest, HttpEnvelopeWithPluginIdResolves)
{
    brpc::Controller controller;
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.request_attachment().append(R"({"input_payload":{},"plugin_id":"plugin-a"})");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(&controller, {});
    EXPECT_TRUE(result.ok);
    EXPECT_EQ("model/1", result.routeKey);
}

TEST_F(LegacyHttpAdapterTest, HttpEnvelopeMissingRouteTargetReturnsInvalidArgument)
{
    brpc::Controller controller;
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.request_attachment().append(R"({"input_payload":{}})");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(&controller, {});
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(LegacyRouteError::kInvalidArgument, result.error);
}

TEST_F(LegacyHttpAdapterTest, HttpEnvelopeWithBothIdAndPluginIdReturnsInvalidArgument)
{
    brpc::Controller controller;
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.request_attachment().append(R"({"input_payload":{},"id":1,"plugin_id":"plugin-a"})");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(&controller, {});
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(LegacyRouteError::kInvalidArgument, result.error);
}

TEST_F(LegacyHttpAdapterTest, HttpEnvelopeInvalidJsonReturnsInvalidArgument)
{
    brpc::Controller controller;
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    controller.request_attachment().append("not-json");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(&controller, {});
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(LegacyRouteError::kInvalidArgument, result.error);
}

TEST_F(LegacyHttpAdapterTest, HttpRawPayloadWithPluginIdResolves)
{
    brpc::Controller controller;
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    const_cast<std::string&>(controller.http_request().unresolved_path()) = "plugin-a";
    const std::string rawPayload = R"({"value":1.00})";
    controller.request_attachment().append(rawPayload);

    const LegacyRouteResolution result = adapter.TryResolveLegacy(&controller, {});
    EXPECT_TRUE(result.ok);
    EXPECT_EQ("model/1", result.routeKey);
    EXPECT_EQ(rawPayload, result.payloadJson);
}

TEST_F(LegacyHttpAdapterTest, HttpRawPayloadWithUnknownPluginIdReturnsNotFound)
{
    brpc::Controller controller;
    controller.http_request().set_method(brpc::HTTP_METHOD_POST);
    const_cast<std::string&>(controller.http_request().unresolved_path()) = "missing";
    controller.request_attachment().append("{}");

    const LegacyRouteResolution result = adapter.TryResolveLegacy(&controller, {});
    EXPECT_FALSE(result.ok);
    EXPECT_EQ(LegacyRouteError::kNotFound, result.error);
}

}  // namespace
}  // namespace dcp

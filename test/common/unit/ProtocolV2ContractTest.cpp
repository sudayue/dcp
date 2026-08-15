/**
 * @file ProtocolV2ContractTest.cpp
 * @brief V2 新协议的字段、服务和新旧代码共存合同测试
 */

#include <string>

#include <gtest/gtest.h>

#include "common_v2.pb.h"
#include "master_control_v2.pb.h"
#include "plugin_registration.pb.h"
#include "plugin_registration_v2.pb.h"
#include "plugin_runtime.pb.h"
#include "plugin_runtime_v2.pb.h"
#include "worker_control.pb.h"
#include "worker_execution.pb.h"
#include "worker_execution_v2.pb.h"

namespace {

TEST(ProtocolV2Contract, PluginRoundTripPreservesCompositeIdentity)
{
    dcp::common::v2::Plugin plugin;
    plugin.set_id(12);
    plugin.set_type(dcp::common::v2::Plugin::MODEL);
    plugin.set_subtype("acoustic");
    plugin.set_name("Bellhop 声场模型");

    std::string serialized;
    ASSERT_TRUE(plugin.SerializeToString(&serialized));

    dcp::common::v2::Plugin parsed;
    ASSERT_TRUE(parsed.ParseFromString(serialized));
    EXPECT_EQ(parsed.id(), 12);
    EXPECT_EQ(parsed.type(), dcp::common::v2::Plugin::MODEL);
    EXPECT_EQ(parsed.subtype(), "acoustic");
    EXPECT_EQ(parsed.name(), "Bellhop 声场模型");
}

TEST(ProtocolV2Contract, ControlPlaneMessagesPreserveRuntimeIdentity)
{
    dcp::worker::v2::RegisterPluginRequest pluginRequest;
    pluginRequest.mutable_plugin()->set_id(12);
    pluginRequest.mutable_plugin()->set_type(dcp::common::v2::Plugin::MODEL);
    pluginRequest.set_endpoint("127.0.0.1:9200");
    pluginRequest.set_instance_id("plugin-instance");

    dcp::master::v2::RegisterWorkerRequest workerRequest;
    workerRequest.set_endpoint("127.0.0.1:9100");
    workerRequest.set_instance_id("worker-instance");
    workerRequest.set_capacity(8);

    dcp::master::v2::ReportPluginsRequest report;
    report.set_endpoint(workerRequest.endpoint());
    report.set_instance_id(workerRequest.instance_id());
    *report.add_plugins() = pluginRequest.plugin();

    EXPECT_EQ(pluginRequest.endpoint(), "127.0.0.1:9200");
    EXPECT_EQ(pluginRequest.instance_id(), "plugin-instance");
    EXPECT_EQ(workerRequest.capacity(), 8U);
    ASSERT_EQ(report.plugins_size(), 1);
    EXPECT_EQ(report.plugins(0).id(), 12);
}

TEST(ProtocolV2Contract, CalculateMessagesUseMinimalResultContract)
{
    dcp::worker::v2::WorkerCalculateRequest workerRequest;
    workerRequest.set_route_key("model/acoustic/12");
    workerRequest.set_data(R"({"frequency":100})");

    dcp::plugin::v2::PluginCalculateResponse pluginResponse;
    pluginResponse.set_success(true);
    pluginResponse.set_data(R"({"pressure":1.0})");
    pluginResponse.set_message("计算成功");

    EXPECT_EQ(workerRequest.route_key(), "model/acoustic/12");
    EXPECT_EQ(workerRequest.data(), R"({"frequency":100})");
    EXPECT_TRUE(pluginResponse.success());
    EXPECT_EQ(pluginResponse.data(), R"({"pressure":1.0})");
    EXPECT_EQ(pluginResponse.message(), "计算成功");
}

TEST(ProtocolV2Contract, ServiceDescriptorsExposeOnlyFrozenMethods)
{
    const auto* masterService = dcp::master::v2::MasterControlService::descriptor();
    ASSERT_NE(masterService, nullptr);
    EXPECT_EQ(masterService->full_name(), "dcp.master.v2.MasterControlService");
    ASSERT_EQ(masterService->method_count(), 3);
    EXPECT_EQ(masterService->method(0)->name(), "RegisterWorker");
    EXPECT_EQ(masterService->method(1)->name(), "WorkerHeartbeat");
    EXPECT_EQ(masterService->method(2)->name(), "ReportPlugins");

    const auto* registrationService = dcp::worker::v2::PluginRegistrationService::descriptor();
    ASSERT_NE(registrationService, nullptr);
    EXPECT_EQ(registrationService->full_name(), "dcp.worker.v2.PluginRegistrationService");
    ASSERT_EQ(registrationService->method_count(), 2);
    EXPECT_EQ(registrationService->method(0)->name(), "RegisterPlugin");
    EXPECT_EQ(registrationService->method(1)->name(), "PluginHeartbeat");

    const auto* workerService = dcp::worker::v2::WorkerExecutionV2Service::descriptor();
    ASSERT_NE(workerService, nullptr);
    EXPECT_EQ(workerService->full_name(), "dcp.worker.v2.WorkerExecutionV2Service");
    ASSERT_EQ(workerService->method_count(), 2);
    EXPECT_EQ(workerService->method(0)->name(), "WorkerProbe");
    EXPECT_EQ(workerService->method(1)->name(), "Calculate");

    const auto* pluginService = dcp::plugin::v2::PluginRuntimeV2Service::descriptor();
    ASSERT_NE(pluginService, nullptr);
    EXPECT_EQ(pluginService->full_name(), "dcp.plugin.v2.PluginRuntimeV2Service");
    ASSERT_EQ(pluginService->method_count(), 2);
    EXPECT_EQ(pluginService->method(0)->name(), "Probe");
    EXPECT_EQ(pluginService->method(1)->name(), "Calculate");
}

TEST(ProtocolV2Contract, LegacyAndV2GeneratedCodeCoexist)
{
    dcp::v1::RegisterWorkerRequest legacyWorker;
    dcp::master::v2::RegisterWorkerRequest v2Worker;
    dcp::worker::v1::RegisterPluginRequest legacyPlugin;
    dcp::worker::v2::RegisterPluginRequest v2Plugin;
    dcp::plugin::v1::CalculateExecutionRequest legacyCalculate;
    dcp::plugin::v2::PluginCalculateRequest v2Calculate;
    dcp::v1::CalculateTaskRequest legacyWorkerCalculate;
    dcp::worker::v2::WorkerCalculateRequest v2WorkerCalculate;

    legacyWorker.set_endpoint("legacy-worker");
    v2Worker.set_endpoint("v2-worker");
    legacyPlugin.set_rpc_endpoint("legacy-plugin");
    v2Plugin.set_endpoint("v2-plugin");
    legacyCalculate.set_payload_json("legacy-data");
    v2Calculate.set_data("v2-data");
    legacyWorkerCalculate.set_payload_json("legacy-worker-data");
    v2WorkerCalculate.set_data("v2-worker-data");

    EXPECT_EQ(legacyWorker.endpoint(), "legacy-worker");
    EXPECT_EQ(v2Worker.endpoint(), "v2-worker");
    EXPECT_EQ(legacyPlugin.rpc_endpoint(), "legacy-plugin");
    EXPECT_EQ(v2Plugin.endpoint(), "v2-plugin");
    EXPECT_EQ(legacyCalculate.payload_json(), "legacy-data");
    EXPECT_EQ(v2Calculate.data(), "v2-data");
    EXPECT_EQ(legacyWorkerCalculate.payload_json(), "legacy-worker-data");
    EXPECT_EQ(v2WorkerCalculate.data(), "v2-worker-data");
}

}  // namespace

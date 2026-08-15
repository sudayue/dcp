/**
 * @file PluginRuntimeV2AdapterTest.cpp
 * @brief Plugin v2 Probe/Calculate Adapter 合同测试
 */

#include <memory>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include "plugins/Core/PluginRuntime.h"
#include "plugins/Core/PluginRuntimeV2Adapter.h"

namespace dcp::plugin {
namespace {

class V2FakeExecutor final : public PluginExecutor
{
public:
    V2FakeExecutor()
    {
        m_descriptor.identity.key = {PluginType::kModel, "acoustic", 12};
        m_descriptor.identity.name = "Bellhop 声场模型";
    }

    const PluginDescriptor& Descriptor() const noexcept override { return m_descriptor; }

    PluginExecuteResult Execute(std::string_view data) override
    {
        ++m_executeCount;
        if (m_failNext) {
            m_failNext = false;
            return {false, {}, "模拟计算失败"};
        }
        return {true, R"({"echo":)" + std::string(data) + "}", {}};
    }

    bool Healthy(std::string& /*errorMessage*/) const override { return true; }

    void FailNext() { m_failNext = true; }
    int ExecuteCount() const noexcept { return m_executeCount; }

private:
    PluginDescriptor m_descriptor;
    bool m_failNext = false;
    int m_executeCount = 0;
};

PluginRuntimeOptions MakeV2Options()
{
    PluginRuntimeOptions options;
    options.instanceId = "plugin-instance-v2";
    options.maxRunning = 1;
    options.maxQueued = 1;
    options.maxPayloadBytes = 1024;
    options.maxResultBytes = 4096;
    return options;
}

TEST(PluginRuntimeV2AdapterTest, ProbeReturnsLogicalIdentityAndRuntimeToken)
{
    auto executor = std::make_unique<V2FakeExecutor>();
    PluginRuntime runtime(std::move(executor), MakeV2Options());
    PluginRuntimeV2Adapter adapter(runtime);

    dcp::plugin::v2::ProbeRequest request;
    dcp::plugin::v2::ProbeResponse response;
    adapter.Probe(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.plugin().id(), 12);
    EXPECT_EQ(response.plugin().type(), dcp::common::v2::Plugin::MODEL);
    EXPECT_EQ(response.plugin().subtype(), "acoustic");
    EXPECT_EQ(response.plugin().name(), "Bellhop 声场模型");
    EXPECT_EQ(response.instance_id(), "plugin-instance-v2");
    runtime.Stop();
}

TEST(PluginRuntimeV2AdapterTest, CalculateDelegatesToSharedRuntimeExecution)
{
    auto executor = std::make_unique<V2FakeExecutor>();
    auto* executorObserver = executor.get();
    PluginRuntime runtime(std::move(executor), MakeV2Options());
    PluginRuntimeV2Adapter adapter(runtime);

    dcp::plugin::v2::PluginCalculateRequest request;
    request.set_data(R"({"frequency":100})");
    dcp::plugin::v2::PluginCalculateResponse response;
    adapter.Calculate(nullptr, &request, &response, nullptr);

    EXPECT_TRUE(response.success());
    EXPECT_EQ(response.data(), R"({"echo":{"frequency":100}})");
    EXPECT_EQ(response.message(), "ok");
    EXPECT_EQ(executorObserver->ExecuteCount(), 1);
    runtime.Stop();
}

TEST(PluginRuntimeV2AdapterTest, CalculatePreservesSharedFailureMapping)
{
    auto executor = std::make_unique<V2FakeExecutor>();
    executor->FailNext();
    PluginRuntime runtime(std::move(executor), MakeV2Options());
    PluginRuntimeV2Adapter adapter(runtime);

    dcp::plugin::v2::PluginCalculateRequest request;
    request.set_data(R"({"frequency":100})");
    dcp::plugin::v2::PluginCalculateResponse response;
    adapter.Calculate(nullptr, &request, &response, nullptr);

    EXPECT_FALSE(response.success());
    EXPECT_TRUE(response.data().empty());
    EXPECT_EQ(response.message(), "模拟计算失败");
    runtime.Stop();
}

TEST(PluginRuntimeV2AdapterTest, LegacyAndV2CalculateShareOneRuntime)
{
    auto executor = std::make_unique<V2FakeExecutor>();
    auto* executorObserver = executor.get();
    PluginRuntime runtime(std::move(executor), MakeV2Options());
    PluginRuntimeV2Adapter adapter(runtime);

    dcp::plugin::v1::CalculateExecutionRequest legacyRequest;
    legacyRequest.set_instance_id("plugin-instance-v2");
    legacyRequest.set_payload_json(R"({"source":"legacy"})");
    dcp::plugin::v1::CalculateExecutionResponse legacyResponse;
    runtime.CalculateExecution(nullptr, &legacyRequest, &legacyResponse, nullptr);

    dcp::plugin::v2::PluginCalculateRequest v2Request;
    v2Request.set_data(R"({"source":"v2"})");
    dcp::plugin::v2::PluginCalculateResponse v2Response;
    adapter.Calculate(nullptr, &v2Request, &v2Response, nullptr);

    EXPECT_EQ(legacyResponse.status().code(), dcp::v1::OPERATION_CODE_OK);
    EXPECT_TRUE(v2Response.success());
    EXPECT_EQ(executorObserver->ExecuteCount(), 2);
    runtime.Stop();
}

}  // namespace
}  // namespace dcp::plugin

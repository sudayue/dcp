/**
 * @file PluginRuntimeV2AdapterTest.cpp
 * @brief Plugin v2 Probe/Calculate Adapter 合同测试
 */

#include <chrono>
#include <future>
#include <memory>
#include <string>
#include <string_view>

#include <gtest/gtest.h>

#include "plugins/Core/PluginRuntime.h"
#include "plugins/Core/PluginRuntimeV2Adapter.h"

namespace dcp::plugin {
namespace {

class Completion final : public google::protobuf::Closure
{
public:
    void Run() override { m_done.set_value(); }
    void Wait() { m_done.get_future().get(); }
    auto Future() { return m_done.get_future(); }

private:
    std::promise<void> m_done;
};

class V2FakeExecutor final : public PluginExecutor
{
public:
    V2FakeExecutor()
    {
        m_identity.key = {PluginType::kModel, "acoustic", 12};
        m_identity.name = "Bellhop 声场模型";
    }

    const PluginIdentity& Identity() const noexcept override { return m_identity; }

    PluginExecuteResult Execute(std::string_view data) override
    {
        if (release.valid()) {
            entered.set_value();
            release.wait();
        }
        ++m_executeCount;
        if (m_failNext) {
            m_failNext = false;
            return {false, {}, "模拟计算失败"};
        }
        return {true, R"({"echo":)" + std::string(data) + "}", {}};
    }

    std::promise<void> entered;
    std::shared_future<void> release;

    void FailNext() { m_failNext = true; }
    int ExecuteCount() const noexcept { return m_executeCount; }

private:
    PluginIdentity m_identity;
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

TEST(PluginRuntimeV2AdapterTest, MissingOrWrongIdentityNeverExecutesAlgorithm)
{
    auto executor = std::make_unique<V2FakeExecutor>();
    auto* observer = executor.get();
    PluginRuntime runtime(std::move(executor), MakeV2Options());
    PluginRuntimeV2Adapter adapter(runtime);
    for (const auto identity : {"", "old-plugin"}) {
        dcp::plugin::v2::PluginCalculateRequest request;
        request.set_expected_instance_id(identity);
        request.set_data("{}");
        dcp::plugin::v2::PluginCalculateResponse response;
        Completion completion;
        adapter.Calculate(nullptr, &request, &response, &completion);
        completion.Wait();
        EXPECT_FALSE(response.success());
        EXPECT_EQ(dcp::plugin::v2::PluginCalculateResponse::INSTANCE_MISMATCH, response.error_code());
    }
    EXPECT_EQ(0, observer->ExecuteCount());
}

TEST(PluginRuntimeV2AdapterTest, CalculateDelegatesToSharedRuntimeExecution)
{
    auto executor = std::make_unique<V2FakeExecutor>();
    auto* executorObserver = executor.get();
    PluginRuntime runtime(std::move(executor), MakeV2Options());
    PluginRuntimeV2Adapter adapter(runtime);

    dcp::plugin::v2::PluginCalculateRequest request;
    request.set_expected_instance_id("plugin-instance-v2");
    request.set_data(R"({"frequency":100})");
    dcp::plugin::v2::PluginCalculateResponse response;
    Completion completion;
    adapter.Calculate(nullptr, &request, &response, &completion);
    completion.Wait();

    EXPECT_TRUE(response.success());
    EXPECT_EQ(response.error_code(), dcp::plugin::v2::PluginCalculateResponse::UNSPECIFIED);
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
    request.set_expected_instance_id("plugin-instance-v2");
    request.set_data(R"({"frequency":100})");
    dcp::plugin::v2::PluginCalculateResponse response;
    Completion completion;
    adapter.Calculate(nullptr, &request, &response, &completion);
    completion.Wait();

    EXPECT_FALSE(response.success());
    EXPECT_EQ(response.error_code(), dcp::plugin::v2::PluginCalculateResponse::EXECUTION_FAILED);
    EXPECT_TRUE(response.data().empty());
    EXPECT_EQ(response.message(), "模拟计算失败");
    runtime.Stop();
}

TEST(PluginRuntimeV2AdapterTest, HandlerReturnsAndOwnsPayloadBeforeAlgorithmCompletes)
{
    auto executor = std::make_unique<V2FakeExecutor>();
    auto* observer = executor.get();
    std::promise<void> release;
    observer->release = release.get_future().share();
    PluginRuntime runtime(std::move(executor), MakeV2Options());
    PluginRuntimeV2Adapter adapter(runtime);
    dcp::plugin::v2::PluginCalculateRequest request;
    request.set_expected_instance_id("plugin-instance-v2");
    request.set_data(R"({"owned":true})");
    dcp::plugin::v2::PluginCalculateResponse response;
    Completion completion;
    auto replied = completion.Future();
    adapter.Calculate(nullptr, &request, &response, &completion);
    request.Clear();
    observer->entered.get_future().wait();
    EXPECT_EQ(std::future_status::timeout, replied.wait_for(std::chrono::milliseconds(20)));
    release.set_value();
    replied.get();
    EXPECT_TRUE(response.success());
    EXPECT_EQ(R"({"echo":{"owned":true}})", response.data());
    runtime.Stop();
}

}  // namespace
}  // namespace dcp::plugin

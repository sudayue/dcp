/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

/**
 * @file PluginHostServiceTest.cpp
 * @brief 插件宿主异常边界与执行资源限制测试
 */

#include <atomic>
#include <chrono>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "PluginHostService.h"

namespace dcp {
namespace {

class TestPlugin final : public IPlugin
{
public:
    explicit TestPlugin(PluginManifest manifest) : m_manifest(std::move(manifest)) {}

    const PluginManifest& GetManifest() const override { return m_manifest; }

    int Execute(const ExecutionContext& /*context*/, ExecutionResult* result) override
    {
        if (throwOnExecute) {
            throw std::runtime_error("测试插件异常");
        }
        const int active = activeExecutions.fetch_add(1) + 1;
        int peak = peakExecutions.load();
        while (active > peak && !peakExecutions.compare_exchange_weak(peak, active)) {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        result->result = output;
        activeExecutions.fetch_sub(1);
        return 0;
    }

    bool IsHealthy() const override
    {
        if (throwOnHealthCheck) {
            throw std::runtime_error("测试健康检查异常");
        }
        return true;
    }

    int Initialize() override { return 0; }

    PluginManifest m_manifest;
    std::string output = "{}";
    bool throwOnExecute = false;
    bool throwOnHealthCheck = false;
    std::atomic<int> activeExecutions{0};
    std::atomic<int> peakExecutions{0};
};

void DestroyTestPlugin(IPlugin* plugin)
{
    delete plugin;
}

PluginManifest MakeManifest()
{
    PluginManifest manifest;
    manifest.pluginId = "host-test-plugin";
    manifest.pluginVersion = "1.0";
    manifest.protocolVersion = 2;
    manifest.algorithms = {"calculate"};
    manifest.maxConcurrency = 1;
    manifest.maxQueueDepth = 16;
    manifest.maxPayloadBytes = 8;
    manifest.maxResultSizeMb = 1;
    return manifest;
}

std::unique_ptr<PluginHostService> MakeService(TestPlugin** plugin)
{
    PluginManifest manifest = MakeManifest();
    auto* rawPlugin = new TestPlugin(manifest);
    *plugin = rawPlugin;
    std::unique_ptr<IPlugin, DestroyPluginFunc> ownedPlugin(rawPlugin, &DestroyTestPlugin);
    return std::make_unique<PluginHostService>(std::move(ownedPlugin), manifest, "instance", "digest");
}

dcp::plugin::v1::PluginExecuteRequest MakeRequest(const std::string& payload = "{}")
{
    dcp::plugin::v1::PluginExecuteRequest request;
    request.set_algorithm("calculate");
    request.set_payload_json(payload);
    return request;
}

TEST(PluginHostServiceTest, ContainsPluginExceptions)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    plugin->throwOnExecute = true;
    const auto request = MakeRequest();
    dcp::plugin::v1::PluginExecuteResponse response;
    service->Execute(nullptr, &request, &response, nullptr);
    EXPECT_NE(response.code(), 0);
    EXPECT_EQ(response.message(), "插件执行异常");
}

TEST(PluginHostServiceTest, ContainsHealthCheckExceptions)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    plugin->throwOnHealthCheck = true;
    dcp::plugin::v1::PluginHealthCheckRequest request;
    dcp::plugin::v1::PluginHealthCheckResponse response;
    service->HealthCheck(nullptr, &request, &response, nullptr);
    EXPECT_NE(response.code(), 0);
}

TEST(PluginHostServiceTest, EnforcesPayloadAndResultLimits)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    const auto oversizedRequest = MakeRequest("123456789");
    dcp::plugin::v1::PluginExecuteResponse payloadResponse;
    service->Execute(nullptr, &oversizedRequest, &payloadResponse, nullptr);
    EXPECT_NE(payloadResponse.code(), 0);

    plugin->output.assign(1024 * 1024 + 1, 'x');
    const auto request = MakeRequest();
    dcp::plugin::v1::PluginExecuteResponse resultResponse;
    service->Execute(nullptr, &request, &resultResponse, nullptr);
    EXPECT_NE(resultResponse.code(), 0);
    EXPECT_FALSE(resultResponse.has_result());
}

TEST(PluginHostServiceTest, DefaultConcurrencyIsSerialized)
{
    TestPlugin* plugin = nullptr;
    auto service = MakeService(&plugin);
    const auto request = MakeRequest();
    std::vector<std::thread> threads;
    std::vector<dcp::plugin::v1::PluginExecuteResponse> responses(8);
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&service, &request, &responses, i]() {
            service->Execute(nullptr, &request, &responses[static_cast<size_t>(i)], nullptr);
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(plugin->peakExecutions.load(), 1);
}

}  // namespace
}  // namespace dcp

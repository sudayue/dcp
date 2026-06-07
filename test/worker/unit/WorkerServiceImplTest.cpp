#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "plugin/PluginRuntime.h"
#include "service/WorkerServiceImpl.h"

namespace dcp {
namespace {

class FakePluginRuntime final : public PluginRuntime {
public:
    bool LoadFromDirectory(const std::string& pluginRootDir) override {
        (void)pluginRootDir;
        return true;
    }

    void StopAll() override {}

    bool HasAlgorithm(const std::string& algorithm) const override {
        return algorithm == "test-runtime";
    }

    std::vector<std::string> ListAlgorithms() const override {
        return {"test-runtime"};
    }

    /// 最后收到的请求（用于测试验证透传字段）
    dcp::plugin::v1::PluginExecuteRequest lastRequest;

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* pluginReq,
                 dcp::plugin::v1::PluginExecuteResponse* pluginResp) override {
        lastRequest.CopyFrom(*pluginReq);

        if (pluginReq->algorithm() != "test-runtime") {
            pluginResp->set_code(404);
            pluginResp->set_message("unknown algorithm");
            return false;
        }

        const std::string& mode = pluginReq->payload_json();

        if (mode == R"({"mode":"transport_error"})") {
            pluginResp->set_code(7001);
            pluginResp->set_message("plugin runtime unavailable");
            return false;
        }
        if (mode == R"({"mode":"business_error"})") {
            pluginResp->set_code(5001);
            pluginResp->set_message("business error");
            return true;
        }

        // 默认返回结果
        dcp::plugin::v1::AlgorithmResult algoResult;
        algoResult.set_result("hello runtime");
        pluginResp->mutable_result()->CopyFrom(algoResult);

        pluginResp->set_code(0);
        pluginResp->set_message("ok");
        return true;
    }
    bool LoadPlugin(const std::string&, PluginInfo*) override { return false; }
    bool UnloadPlugin(const std::string&) override { return false; }
    std::vector<PluginInfo> ListLoadedPlugins() const override { return {}; }
};

}  // namespace

TEST(WorkerServiceImplTest, ResultIsReturnedToCaller) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-text");
    request.set_algorithm("test-runtime");
    request.set_payload_json(R"({"mode":"text"})");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 0);
    EXPECT_EQ(response.message(), "ok");
    ASSERT_TRUE(response.has_result());
    EXPECT_EQ(response.result().result(), "hello runtime");
}

TEST(WorkerServiceImplTest, BusinessErrorBecomesWorkerFailure) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-error");
    request.set_algorithm("test-runtime");
    request.set_payload_json(R"({"mode":"business_error"})");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 5001);
    EXPECT_EQ(response.message(), "business error");
}

TEST(WorkerServiceImplTest, TransportErrorBecomesWorkerFailure) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-transport");
    request.set_algorithm("test-runtime");
    request.set_payload_json(R"({"mode":"transport_error"})");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 7001);
    EXPECT_EQ(response.message(), "plugin runtime unavailable");
}

TEST(WorkerServiceImplTest, PluginIdIsPassedThroughToPluginRuntime) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-plugin-id");
    request.set_algorithm("test-runtime");
    request.set_plugin_id("abc123def456");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    // 验证 plugin_id 被正确透传到 PluginExecuteRequest
    EXPECT_EQ(runtime.lastRequest.plugin_id(), "abc123def456");
    EXPECT_EQ(runtime.lastRequest.algorithm(), "test-runtime");
    EXPECT_EQ(response.code(), 0);
}

}  // namespace dcp

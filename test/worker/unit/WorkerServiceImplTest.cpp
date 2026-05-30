#include <gtest/gtest.h>

#include <filesystem>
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

    bool Execute(const google::protobuf::Message* request,
                 google::protobuf::Message* response) override {
        auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
        auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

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
};

}  // namespace

TEST(WorkerServiceImplTest, ResultIsReturnedToCaller) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime, std::filesystem::temp_directory_path().string());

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
    WorkerServiceImpl service(&runtime, std::filesystem::temp_directory_path().string());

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
    WorkerServiceImpl service(&runtime, std::filesystem::temp_directory_path().string());

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-transport");
    request.set_algorithm("test-runtime");
    request.set_payload_json(R"({"mode":"transport_error"})");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 7001);
    EXPECT_EQ(response.message(), "plugin runtime unavailable");
}

}  // namespace dcp

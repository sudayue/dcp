#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "plugin/PluginRuntime.h"
#include "service/WorkerServiceImpl.h"

namespace dcp {
namespace {

/**
 * @brief 构造包含 JsonPayload 的 Any
 */
void PackJsonPayload(const std::string& json, google::protobuf::Any* any) {
    dcp::plugin::v1::JsonPayload payload;
    payload.set_json(json);
    any->PackFrom(payload);
}

/**
 * @brief 从 Any 中解包 AlgorithmResult
 */
dcp::plugin::v1::AlgorithmResult UnpackAlgorithmResult(const google::protobuf::Any& any) {
    dcp::plugin::v1::AlgorithmResult result;
    any.UnpackTo(&result);
    return result;
}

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

        // 从 payload(Any) 解包 JsonPayload
        std::string mode;
        if (pluginReq->payload().Is<dcp::plugin::v1::JsonPayload>()) {
            dcp::plugin::v1::JsonPayload jsonPayload;
            pluginReq->payload().UnpackTo(&jsonPayload);
            mode = jsonPayload.json();
        }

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
        if (mode == R"({"mode":"file_ref"})") {
            const auto resultPath = std::filesystem::path(pluginReq->output_dir()) / "plugin-result.txt";
            std::ofstream(resultPath) << "hello file runtime";

            dcp::plugin::v1::AlgorithmResult algoResult;
            algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
            algoResult.set_result_path(resultPath.string());
            algoResult.set_result_filename("plugin-result.txt");
            pluginResp->mutable_result()->PackFrom(algoResult);

            pluginResp->set_code(0);
            pluginResp->set_message("ok");
            return true;
        }

        // 默认返回 TEXT 结果
        dcp::plugin::v1::AlgorithmResult algoResult;
        algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_TEXT);
        algoResult.set_result_data("hello runtime");
        algoResult.set_result_filename("result.txt");
        pluginResp->mutable_result()->PackFrom(algoResult);

        pluginResp->set_code(0);
        pluginResp->set_message("ok");
        return true;
    }
};

}  // namespace

TEST(WorkerServiceImplTest, TextResultIsReturnedToCaller) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime, std::filesystem::temp_directory_path().string());

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-text");
    request.set_algorithm("test-runtime");
    PackJsonPayload(R"({"mode":"text"})", request.mutable_payload());

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 0);
    EXPECT_EQ(response.message(), "ok");
    ASSERT_TRUE(response.result().Is<dcp::plugin::v1::AlgorithmResult>());
    auto algoResult = UnpackAlgorithmResult(response.result());
    EXPECT_EQ(algoResult.result_type(), dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_TEXT);
    EXPECT_EQ(algoResult.result_data(), "hello runtime");
    EXPECT_EQ(algoResult.result_filename(), "result.txt");
}

TEST(WorkerServiceImplTest, BusinessErrorBecomesWorkerFailure) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime, std::filesystem::temp_directory_path().string());

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-error");
    request.set_algorithm("test-runtime");
    PackJsonPayload(R"({"mode":"business_error"})", request.mutable_payload());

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
    PackJsonPayload(R"({"mode":"transport_error"})", request.mutable_payload());

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 7001);
    EXPECT_EQ(response.message(), "plugin runtime unavailable");
}

TEST(WorkerServiceImplTest, FileRefResultIsMaterializedToCaller) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime, std::filesystem::temp_directory_path().string());

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-file-ref");
    request.set_algorithm("test-runtime");
    PackJsonPayload(R"({"mode":"file_ref"})", request.mutable_payload());

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 0);
    ASSERT_TRUE(response.result().Is<dcp::plugin::v1::AlgorithmResult>());
    auto algoResult = UnpackAlgorithmResult(response.result());
    EXPECT_EQ(algoResult.result_type(), dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    EXPECT_EQ(algoResult.result_data(), "hello file runtime");
    EXPECT_EQ(algoResult.result_filename(), "plugin-result.txt");
}

}  // namespace dcp

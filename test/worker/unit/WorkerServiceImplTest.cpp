#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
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

    bool Execute(const std::string& algorithm,
                 const std::string& requestId,
                 const std::string& payloadJson,
                 const std::string& outputDir,
                 PluginExecutionResult* result) override {
        (void)requestId;
        if (algorithm != "test-runtime") {
            result->code = 404;
            result->message = "unknown algorithm";
            return false;
        }
        if (payloadJson == R"({"mode":"transport_error"})") {
            result->code = 7001;
            result->message = "plugin runtime unavailable";
            return false;
        }
        if (payloadJson == R"({"mode":"business_error"})") {
            result->code = 5001;
            result->message = "business error";
            return true;
        }
        if (payloadJson == R"({"mode":"file_ref"})") {
            const auto resultPath = std::filesystem::path(outputDir) / "plugin-result.txt";
            std::ofstream(resultPath) << "hello file runtime";
            result->code = 0;
            result->message = "ok";
            result->resultType = dcp::plugin::v1::PLUGIN_RESULT_TYPE_FILE_REF;
            result->resultPath = resultPath.string();
            result->resultFilename = "plugin-result.txt";
            return true;
        }
        result->code = 0;
        result->message = "ok";
        result->resultType = dcp::plugin::v1::PLUGIN_RESULT_TYPE_TEXT;
        result->resultData = "hello runtime";
        result->resultFilename = "result.txt";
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
    request.set_payload_json(R"({"mode":"text"})");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_TRUE(response.success());
    EXPECT_EQ(response.code(), 0);
    EXPECT_EQ(response.message(), "ok");
    EXPECT_EQ(response.result_data(), "hello runtime");
    ASSERT_TRUE(response.has_result_filename());
    EXPECT_EQ(response.result_filename(), "result.txt");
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

    EXPECT_FALSE(response.success());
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

    EXPECT_FALSE(response.success());
    EXPECT_EQ(response.code(), 7001);
    EXPECT_EQ(response.message(), "plugin runtime unavailable");
}

TEST(WorkerServiceImplTest, FileRefResultIsMaterializedToCaller) {
    FakePluginRuntime runtime;
    WorkerServiceImpl service(&runtime, std::filesystem::temp_directory_path().string());

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-file-ref");
    request.set_algorithm("test-runtime");
    request.set_payload_json(R"({"mode":"file_ref"})");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_TRUE(response.success());
    EXPECT_EQ(response.code(), 0);
    EXPECT_EQ(response.result_data(), "hello file runtime");
    ASSERT_TRUE(response.has_result_filename());
    EXPECT_EQ(response.result_filename(), "plugin-result.txt");
}

}  // namespace dcp

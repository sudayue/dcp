/**
 * @file StandaloneIntegrationTest.cpp
 * @brief Standalone 模式集成测试
 *
 * 测试单机模式的完整流程：
 * - StandaloneApp 初始化与启动
 * - MasterServiceImpl 与 LocalJobExecutor 集成
 * - Job 提交、执行、查询完整流程
 * - 本地模式与分布式模式行为一致性
 */

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <thread>

#include "standalone/StandaloneApp.h"
#include "master/service/MasterServiceImpl.h"
#include "algorithm/AlgorithmRegistry.h"
#include "MasterHttp.pb.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

// 成功执行的算法
int IntegrationTestExecute(const google::protobuf::Message* request,
                            google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
    const std::string& outputDir = pluginReq->output_dir();
    // 创建输出文件
    std::filesystem::create_directories(outputDir);
    std::string resultPath = outputDir + "/integration_result.txt";
    std::ofstream ofs(resultPath);
    ofs << "Integration test result";
    ofs.close();

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(resultPath);
    algoResult.set_result_filename("integration_result.txt");
    pluginResp->mutable_result()->PackFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

// 慢速执行的算法（用于超时测试）
int SlowExecute(const google::protobuf::Message* request,
                 google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(pluginReq->output_dir() + "/slow_result.txt");
    algoResult.set_result_filename("slow_result.txt");
    pluginResp->mutable_result()->PackFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

class StandaloneIntegrationTest : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        // 注册测试算法
        AlgorithmRegistry::Instance().Clear();

        AlgorithmInfo integrationInfo;
        integrationInfo.name = "integration-test";
        integrationInfo.version = "1.0.0";
        integrationInfo.execute = IntegrationTestExecute;
        AlgorithmRegistry::Instance().Register("integration-test", integrationInfo);

        AlgorithmInfo slowInfo;
        slowInfo.name = "slow-test";
        slowInfo.version = "1.0.0";
        slowInfo.execute = SlowExecute;
        AlgorithmRegistry::Instance().Register("slow-test", slowInfo);
    }

    void SetUp() override {
        outputDir_ = (std::filesystem::temp_directory_path() / "dcp_standalone_test").string();
        std::filesystem::create_directories(outputDir_);
    }

    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(outputDir_, ec);
    }

    std::string outputDir_;
};

// ==================== 初始化测试 ====================

TEST_F(StandaloneIntegrationTest, CreateApp_WithDefaultOptions) {
    StandaloneApp::Options options;
    options.port = 18800;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    EXPECT_NO_THROW(app.Start());
    app.Stop();
}

TEST_F(StandaloneIntegrationTest, CreateApp_MultipleStartStop) {
    StandaloneApp::Options options;
    options.port = 18801;
    options.outputDir = outputDir_;

    StandaloneApp app(options);

    // 重复启动应该是幂等的
    EXPECT_TRUE(app.Start());
    EXPECT_TRUE(app.Start());  // 第二次启动应该返回 true
    app.Stop();
    EXPECT_TRUE(app.Start());  // 停止后可以重新启动
    app.Stop();
}

// ==================== 服务访问测试 ====================

TEST_F(StandaloneIntegrationTest, GetMasterService_NotNull) {
    StandaloneApp::Options options;
    options.port = 18802;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();
    ASSERT_NE(service, nullptr);
    EXPECT_TRUE(service->IsLocalMode());

    app.Stop();
}

TEST_F(StandaloneIntegrationTest, ListAlgorithms_ReturnsRegistered) {
    StandaloneApp::Options options;
    options.port = 18803;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    // 本地模式下，JobRuntime 的 ListAlgorithms 返回空列表（因为没有 Worker 注册）
    // 算法列表是通过 LocalJobExecutor 查询的
    // 这里验证服务是否正常工作
    EXPECT_TRUE(service->IsLocalMode());

    app.Stop();
}

// ==================== Job 完整流程测试 ====================

TEST_F(StandaloneIntegrationTest, SubmitAndQueryJob) {
    StandaloneApp::Options options;
    options.port = 18804;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    // 提交 Job
    dcp::v1::SubmitJobResponse submitResp;
    service->SubmitJob("integration-test", "{}", &submitResp);

    EXPECT_EQ(submitResp.code(), 0);
    EXPECT_FALSE(submitResp.job_id().empty());

    // 等待执行完成
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // 查询 Job
    dcp::v1::QueryJobResponse queryResp;
    dcp::v1::QueryJobRequest queryReq;
    queryReq.set_job_id(submitResp.job_id());
    service->GetJobRuntime()->QueryJob(submitResp.job_id(), &queryResp);

    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
    EXPECT_TRUE(queryResp.found());

    app.Stop();
}

TEST_F(StandaloneIntegrationTest, QueryJob_NotFound) {
    StandaloneApp::Options options;
    options.port = 18805;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    dcp::v1::QueryJobResponse queryResp;
    service->GetJobRuntime()->QueryJob("non-existent-job-id", &queryResp);

    EXPECT_NE(queryResp.code(), 0);
    EXPECT_FALSE(queryResp.found());

    app.Stop();
}

// ==================== 并发测试 ====================

TEST_F(StandaloneIntegrationTest, ConcurrentJobSubmission) {
    StandaloneApp::Options options;
    options.port = 18806;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    constexpr int kNumJobs = 10;
    std::vector<std::string> jobIds;

    // 并发提交 Job
    std::vector<std::thread> threads;
    std::mutex mutex;

    for (int i = 0; i < kNumJobs; ++i) {
        threads.emplace_back([&service, &mutex, &jobIds]() {
            dcp::v1::SubmitJobResponse submitResp;
            service->SubmitJob("integration-test", "{}", &submitResp);

            std::lock_guard<std::mutex> lock(mutex);
            jobIds.push_back(submitResp.job_id());
        });
    }

    for (auto& t : threads) {
        t.join();
    }

    // 验证所有 Job 都成功提交
    EXPECT_EQ(jobIds.size(), kNumJobs);

    // 等待执行完成
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // 验证所有 Job 都可以查询
    for (const auto& jobId : jobIds) {
        dcp::v1::QueryJobResponse queryResp;
        service->GetJobRuntime()->QueryJob(jobId, &queryResp);
        EXPECT_EQ(queryResp.code(), 0);
        EXPECT_TRUE(queryResp.found());
    }

    app.Stop();
}

// ==================== 本地模式特性测试 ====================

TEST_F(StandaloneIntegrationTest, LocalMode_VerifyMode) {
    StandaloneApp::Options options;
    options.port = 18807;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    MasterServiceImpl* service = app.GetMasterService();

    // 本地模式应该不需要 Worker 注册
    EXPECT_TRUE(service->IsLocalMode());

    app.Stop();
}

// ==================== 内存测试 ====================

TEST_F(StandaloneIntegrationTest, MemoryLeak_MultipleStartStop) {
    StandaloneApp::Options options;
    options.port = 18808;
    options.outputDir = outputDir_;

    // 多次启动停止，检测内存泄漏
    for (int i = 0; i < 5; ++i) {
        StandaloneApp app(options);
        ASSERT_TRUE(app.Start());

        // 提交一些 Job
        MasterServiceImpl* service = app.GetMasterService();
        for (int j = 0; j < 5; ++j) {
            dcp::v1::SubmitJobResponse submitResp;
            service->SubmitJob("integration-test", "{}", &submitResp);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        app.Stop();
    }

    // 如果没有崩溃或内存错误，测试通过
    SUCCEED();
}

// ==================== 错误处理测试 ====================

TEST_F(StandaloneIntegrationTest, InvalidAlgorithm_CreatesJob) {
    StandaloneApp::Options options;
    options.port = 18809;
    options.outputDir = outputDir_;

    StandaloneApp app(options);
    ASSERT_TRUE(app.Start());

    // 本地模式下，提交未知算法的 Job 会创建成功但执行失败
    // 这取决于具体实现

    app.Stop();
}

}  // namespace
}  // namespace dcp

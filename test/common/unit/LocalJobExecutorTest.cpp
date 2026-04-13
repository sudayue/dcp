/**
 * @file LocalJobExecutorTest.cpp
 * @brief LocalJobExecutor 单元测试
 *
 * 测试本地作业执行器的核心功能：
 * - 执行委托到 PluginRuntime
 * - 错误处理
 * - 算法查询
 */

#include <gtest/gtest.h>

#include <filesystem>

#include "executor/LocalJobExecutor.h"
#include "plugin/PluginRuntimeInProcess.h"
#include "algorithm/AlgorithmRegistry.h"

namespace dcp {
namespace {

// 成功执行的算法
int SuccessExecute(const std::string& /*payloadJson*/,
                    const std::string& outputDir,
                    std::string* outputPath,
                    std::string* outputFilename) {
    *outputPath = outputDir + "/success.txt";
    *outputFilename = "success.txt";
    return 0;
}

// 失败执行的算法
int FailExecute(const std::string& /*payloadJson*/,
                 const std::string& /*outputDir*/,
                 std::string* /*outputPath*/,
                 std::string* /*outputFilename*/) {
    return -1;
}

// 注册测试算法
void RegisterTestAlgorithms() {
    AlgorithmRegistry::Instance().Clear();
    
    AlgorithmInfo successInfo;
    successInfo.name = "success-algo";
    successInfo.version = "1.0.0";
    successInfo.execute = SuccessExecute;
    AlgorithmRegistry::Instance().Register("success-algo", successInfo);

    AlgorithmInfo failInfo;
    failInfo.name = "fail-algo";
    failInfo.version = "1.0.0";
    failInfo.execute = FailExecute;
    AlgorithmRegistry::Instance().Register("fail-algo", failInfo);
}

class LocalJobExecutorTest : public ::testing::Test {
protected:
    void SetUp() override {
        RegisterTestAlgorithms();
        runtime_ = std::make_unique<PluginRuntimeInProcess>();
        runtime_->LoadFromDirectory("");
        executor_ = std::make_unique<LocalJobExecutor>(runtime_.get());
    }

    void TearDown() override {
        executor_.reset();
        runtime_.reset();
    }

    std::unique_ptr<PluginRuntimeInProcess> runtime_;
    std::unique_ptr<LocalJobExecutor> executor_;
};

// ==================== 基本功能测试 ====================

TEST_F(LocalJobExecutorTest, HasAlgorithm_ReturnsTrueForRegistered) {
    EXPECT_TRUE(executor_->HasAlgorithm("success-algo"));
    EXPECT_TRUE(executor_->HasAlgorithm("fail-algo"));
}

TEST_F(LocalJobExecutorTest, HasAlgorithm_ReturnsFalseForUnknown) {
    EXPECT_FALSE(executor_->HasAlgorithm("unknown-algo"));
}

TEST_F(LocalJobExecutorTest, ListAlgorithms_ReturnsRegistered) {
    auto algorithms = executor_->ListAlgorithms();
    EXPECT_EQ(algorithms.size(), 2);
    
    bool foundSuccess = false, foundFail = false;
    for (const auto& name : algorithms) {
        if (name == "success-algo") foundSuccess = true;
        if (name == "fail-algo") foundFail = true;
    }
    EXPECT_TRUE(foundSuccess);
    EXPECT_TRUE(foundFail);
}

// ==================== 执行测试 ====================

TEST_F(LocalJobExecutorTest, Execute_Success) {
    JobExecutionResult result;
    bool executed = executor_->Execute(
        "job-1", "success-algo", "{}", "/tmp", &result);
    
    EXPECT_TRUE(executed);
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.code, 0);
    EXPECT_TRUE(result.hasFilename);
    EXPECT_EQ(result.resultFilename, "success.txt");
}

TEST_F(LocalJobExecutorTest, Execute_AlgorithmFailure) {
    JobExecutionResult result;
    bool executed = executor_->Execute(
        "job-2", "fail-algo", "{}", "/tmp", &result);

    EXPECT_FALSE(executed);  // 执行返回 false（算法执行失败）
    EXPECT_FALSE(result.success);  // 业务也失败
    EXPECT_NE(result.code, 0);
}

TEST_F(LocalJobExecutorTest, Execute_UnknownAlgorithm) {
    JobExecutionResult result;
    bool executed = executor_->Execute(
        "job-3", "unknown-algo", "{}", "/tmp", &result);
    
    EXPECT_FALSE(executed);
    EXPECT_FALSE(result.success);
    EXPECT_EQ(result.code, 4004);
    EXPECT_TRUE(result.message.find("unknown algorithm") != std::string::npos);
}

// ==================== 空指针测试 ====================

TEST_F(LocalJobExecutorTest, Execute_NullRuntime) {
    LocalJobExecutor nullExecutor(nullptr);
    
    JobExecutionResult result;
    bool executed = nullExecutor.Execute(
        "job-4", "success-algo", "{}", "/tmp", &result);
    
    EXPECT_FALSE(executed);
    EXPECT_EQ(result.code, 500);
}

TEST_F(LocalJobExecutorTest, HasAlgorithm_NullRuntime) {
    LocalJobExecutor nullExecutor(nullptr);
    EXPECT_FALSE(nullExecutor.HasAlgorithm("any-algo"));
}

TEST_F(LocalJobExecutorTest, ListAlgorithms_NullRuntime) {
    LocalJobExecutor nullExecutor(nullptr);
    auto algorithms = nullExecutor.ListAlgorithms();
    EXPECT_TRUE(algorithms.empty());
}

// ==================== 框架设计验证 ====================

TEST_F(LocalJobExecutorTest, InterfaceContract) {
    // 验证 LocalJobExecutor 实现了 JobExecutor 接口
    JobExecutor* executor = executor_.get();
    
    // HasAlgorithm 不抛异常
    EXPECT_NO_THROW(executor->HasAlgorithm("success-algo"));
    
    // ListAlgorithms 返回有效结果
    auto algorithms = executor->ListAlgorithms();
    EXPECT_EQ(algorithms.size(), 2u);
    
    // Execute 填充 result 结构
    JobExecutionResult result;
    EXPECT_NO_THROW(executor->Execute("job-5", "success-algo", "{}", "/tmp", &result));
    EXPECT_EQ(result.code, 0);
}

}  // namespace
}  // namespace dcp

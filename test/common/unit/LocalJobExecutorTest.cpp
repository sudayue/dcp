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
#include "plugin/PluginConstants.h"
#include "plugin/PluginRuntime.h"
#include "algorithm/AlgorithmRegistry.h"

namespace dcp {
namespace {

// 成功执行的算法
int SuccessExecute(const google::protobuf::Message* request,
                    google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(pluginReq->output_dir() + "/success.txt");
    algoResult.set_result_filename("success.txt");
    pluginResp->mutable_result()->CopyFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

// 失败执行的算法
int FailExecute(const google::protobuf::Message* /*request*/,
                 google::protobuf::Message* /*response*/) {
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

// 测试用轻量 PluginRuntime 实现，直接委托给 AlgorithmRegistry
class TestPluginRuntime : public PluginRuntime {
public:
    bool LoadFromDirectory(const std::string&) override {
        auto algorithms = AlgorithmRegistry::Instance().ListAlgorithms();
        m_loaded = !algorithms.empty();
        return m_loaded;
    }
    void StopAll() override { m_loaded = false; }
    bool HasAlgorithm(const std::string& algorithm) const override {
        return AlgorithmRegistry::Instance().HasAlgorithm(algorithm);
    }
    std::vector<std::string> ListAlgorithms() const override {
        return AlgorithmRegistry::Instance().ListAlgorithms();
    }
    bool Execute(const google::protobuf::Message* request,
                 google::protobuf::Message* response) override {
        auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
        auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);
        auto info = AlgorithmRegistry::Instance().GetAlgorithm(pluginReq->algorithm());
        if (!info.has_value()) {
            pluginResp->set_code(kPluginErrorUnknownAlgorithm);
            pluginResp->set_message("unknown algorithm: " + pluginReq->algorithm());
            return false;
        }
        const int rc = info->execute(request, response);
        if (rc != 0 && pluginResp->code() == 0) {
            pluginResp->set_code(kPluginErrorBusinessError);
        }
        return rc == 0;
    }
private:
    bool m_loaded = false;
};

class LocalJobExecutorTest : public ::testing::Test {
protected:
    void SetUp() override {
        RegisterTestAlgorithms();
        runtime_ = std::make_unique<TestPluginRuntime>();
        runtime_->LoadFromDirectory("");
        executor_ = std::make_unique<LocalJobExecutor>(runtime_.get());
    }

    void TearDown() override {
        executor_.reset();
        runtime_.reset();
    }

    std::unique_ptr<TestPluginRuntime> runtime_;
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
    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_request_id("job-1");
    req.set_algorithm("success-algo");
    req.set_payload_json("{}");
    req.set_output_dir("/tmp");

    dcp::plugin::v1::PluginExecuteResponse resp;
    bool executed = executor_->Execute(&req, &resp);

    EXPECT_TRUE(executed);
    EXPECT_EQ(resp.code(), 0);
    ASSERT_TRUE(resp.has_result());
    EXPECT_EQ(resp.result().result_filename(), "success.txt");
}

TEST_F(LocalJobExecutorTest, Execute_AlgorithmFailure) {
    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_request_id("job-2");
    req.set_algorithm("fail-algo");
    req.set_payload_json("{}");
    req.set_output_dir("/tmp");

    dcp::plugin::v1::PluginExecuteResponse resp;
    bool executed = executor_->Execute(&req, &resp);

    EXPECT_FALSE(executed);  // 执行返回 false（算法执行失败）
    EXPECT_NE(resp.code(), 0);
}

TEST_F(LocalJobExecutorTest, Execute_UnknownAlgorithm) {
    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_request_id("job-3");
    req.set_algorithm("unknown-algo");
    req.set_payload_json("{}");
    req.set_output_dir("/tmp");

    dcp::plugin::v1::PluginExecuteResponse resp;
    bool executed = executor_->Execute(&req, &resp);

    EXPECT_FALSE(executed);
    EXPECT_EQ(resp.code(), 4004);
    EXPECT_TRUE(resp.message().find("unknown algorithm") != std::string::npos);
}

// ==================== 空指针测试 ====================

TEST_F(LocalJobExecutorTest, Execute_NullRuntime) {
    LocalJobExecutor nullExecutor(nullptr);

    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_request_id("job-4");
    req.set_algorithm("success-algo");
    req.set_payload_json("{}");
    req.set_output_dir("/tmp");

    dcp::plugin::v1::PluginExecuteResponse resp;
    bool executed = nullExecutor.Execute(&req, &resp);

    EXPECT_FALSE(executed);
    EXPECT_EQ(resp.code(), kPluginErrorTransportError);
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

    // Execute 填充 response
    dcp::plugin::v1::PluginExecuteRequest req;
    req.set_request_id("job-5");
    req.set_algorithm("success-algo");
    req.set_payload_json("{}");
    req.set_output_dir("/tmp");

    dcp::plugin::v1::PluginExecuteResponse resp;
    EXPECT_NO_THROW(executor->Execute(&req, &resp));
    EXPECT_EQ(resp.code(), 0);
}

}  // namespace
}  // namespace dcp

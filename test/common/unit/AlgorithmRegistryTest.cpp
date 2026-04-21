/**
 * @file AlgorithmRegistryTest.cpp
 * @brief AlgorithmRegistry 单元测试
 *
 * 测试算法注册表的核心功能：
 * - 算法注册与查询
 * - 算法列表
 * - 线程安全
 */

#include <gtest/gtest.h>

#include <thread>
#include <vector>

#include "algorithm/AlgorithmRegistry.h"

namespace dcp {
namespace {

// 测试用的算法执行函数
int TestExecuteFunc(const google::protobuf::Message* request,
                     google::protobuf::Message* response) {
    auto* pluginReq = static_cast<const dcp::plugin::v1::PluginExecuteRequest*>(request);
    auto* pluginResp = static_cast<dcp::plugin::v1::PluginExecuteResponse*>(response);

    dcp::plugin::v1::AlgorithmResult algoResult;
    algoResult.set_result_type(dcp::plugin::v1::AlgorithmResult::RESULT_TYPE_FILE_REF);
    algoResult.set_result_path(pluginReq->output_dir() + "/test_result.txt");
    algoResult.set_result_filename("test_result.txt");
    pluginResp->mutable_result()->PackFrom(algoResult);

    pluginResp->set_code(0);
    pluginResp->set_message("ok");
    return 0;
}

class AlgorithmRegistryTest : public ::testing::Test {
protected:
    void SetUp() override {
        // 每个测试前清空注册表
        AlgorithmRegistry::Instance().Clear();
    }
};

// ==================== 基本功能测试 ====================

TEST_F(AlgorithmRegistryTest, RegisterAndRetrieve) {
    AlgorithmInfo info;
    info.name = "test-algorithm";
    info.version = "1.0.0";
    info.execute = TestExecuteFunc;

    AlgorithmRegistry::Instance().Register("test-algorithm", info);

    EXPECT_TRUE(AlgorithmRegistry::Instance().HasAlgorithm("test-algorithm"));
    
    const auto* retrieved = AlgorithmRegistry::Instance().GetAlgorithm("test-algorithm");
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(retrieved->name, "test-algorithm");
    EXPECT_EQ(retrieved->version, "1.0.0");
}

TEST_F(AlgorithmRegistryTest, HasAlgorithm_ReturnsFalseForUnknown) {
    EXPECT_FALSE(AlgorithmRegistry::Instance().HasAlgorithm("unknown-algorithm"));
}

TEST_F(AlgorithmRegistryTest, GetAlgorithm_ReturnsNullptrForUnknown) {
    const auto* retrieved = AlgorithmRegistry::Instance().GetAlgorithm("unknown-algorithm");
    EXPECT_EQ(retrieved, nullptr);
}

TEST_F(AlgorithmRegistryTest, ListAlgorithms_Empty) {
    auto algorithms = AlgorithmRegistry::Instance().ListAlgorithms();
    EXPECT_TRUE(algorithms.empty());
}

TEST_F(AlgorithmRegistryTest, ListAlgorithms_Multiple) {
    AlgorithmInfo info1;
    info1.name = "algo-1";
    info1.execute = TestExecuteFunc;
    AlgorithmRegistry::Instance().Register("algo-1", info1);

    AlgorithmInfo info2;
    info2.name = "algo-2";
    info2.execute = TestExecuteFunc;
    AlgorithmRegistry::Instance().Register("algo-2", info2);

    auto algorithms = AlgorithmRegistry::Instance().ListAlgorithms();
    EXPECT_EQ(algorithms.size(), 2);
    
    // 验证两个算法都在列表中
    bool found1 = false, found2 = false;
    for (const auto& name : algorithms) {
        if (name == "algo-1") found1 = true;
        if (name == "algo-2") found2 = true;
    }
    EXPECT_TRUE(found1);
    EXPECT_TRUE(found2);
}

// ==================== 覆盖测试 ====================

TEST_F(AlgorithmRegistryTest, RegisterOverwrites) {
    AlgorithmInfo info1;
    info1.name = "test-algo";
    info1.version = "1.0.0";
    info1.execute = TestExecuteFunc;
    AlgorithmRegistry::Instance().Register("test-algo", info1);

    AlgorithmInfo info2;
    info2.name = "test-algo";
    info2.version = "2.0.0";
    info2.execute = TestExecuteFunc;
    AlgorithmRegistry::Instance().Register("test-algo", info2);

    const auto* retrieved = AlgorithmRegistry::Instance().GetAlgorithm("test-algo");
    ASSERT_NE(retrieved, nullptr);
    EXPECT_EQ(retrieved->version, "2.0.0");
}

// ==================== 执行函数测试 ====================

TEST_F(AlgorithmRegistryTest, ExecuteFunction_Works) {
    AlgorithmInfo info;
    info.name = "exec-test";
    info.execute = TestExecuteFunc;
    AlgorithmRegistry::Instance().Register("exec-test", info);

    const auto* retrieved = AlgorithmRegistry::Instance().GetAlgorithm("exec-test");
    ASSERT_NE(retrieved, nullptr);

    dcp::plugin::v1::PluginExecuteRequest req;
    dcp::plugin::v1::JsonPayload jsonPayload;
    jsonPayload.set_json("{}");
    req.mutable_payload()->PackFrom(jsonPayload);
    req.set_output_dir("/tmp");
    dcp::plugin::v1::PluginExecuteResponse resp;
    int result = retrieved->execute(&req, &resp);
    EXPECT_EQ(result, 0);
    ASSERT_TRUE(resp.result().Is<dcp::plugin::v1::AlgorithmResult>());
    dcp::plugin::v1::AlgorithmResult algoResult;
    resp.result().UnpackTo(&algoResult);
    EXPECT_EQ(algoResult.result_path(), "/tmp/test_result.txt");
    EXPECT_EQ(algoResult.result_filename(), "test_result.txt");
}

// ==================== 线程安全测试 ====================

TEST_F(AlgorithmRegistryTest, ThreadSafety_ConcurrentRegister) {
    constexpr int kNumThreads = 10;
    constexpr int kAlgorithmsPerThread = 100;
    
    std::vector<std::thread> threads;
    for (int t = 0; t < kNumThreads; ++t) {
        threads.emplace_back([t]() {
            for (int i = 0; i < kAlgorithmsPerThread; ++i) {
                AlgorithmInfo info;
                info.name = "thread-" + std::to_string(t) + "-algo-" + std::to_string(i);
                info.execute = TestExecuteFunc;
                AlgorithmRegistry::Instance().Register(info.name, info);
            }
        });
    }
    
    for (auto& t : threads) {
        t.join();
    }
    
    auto algorithms = AlgorithmRegistry::Instance().ListAlgorithms();
    EXPECT_EQ(algorithms.size(), static_cast<size_t>(kNumThreads * kAlgorithmsPerThread));
}

TEST_F(AlgorithmRegistryTest, ThreadSafety_ConcurrentRead) {
    // 先注册一些算法
    for (int i = 0; i < 100; ++i) {
        AlgorithmInfo info;
        info.name = "algo-" + std::to_string(i);
        info.execute = TestExecuteFunc;
        AlgorithmRegistry::Instance().Register(info.name, info);
    }
    
    constexpr int kNumThreads = 10;
    std::vector<std::thread> threads;
    std::atomic<int> successCount{0};
    
    for (int t = 0; t < kNumThreads; ++t) {
        threads.emplace_back([&successCount]() {
            for (int i = 0; i < 100; ++i) {
                std::string name = "algo-" + std::to_string(i);
                if (AlgorithmRegistry::Instance().HasAlgorithm(name)) {
                    successCount++;
                }
            }
        });
    }
    
    for (auto& t : threads) {
        t.join();
    }
    
    EXPECT_EQ(successCount.load(), kNumThreads * 100);
}

// ==================== Clear 测试 ====================

TEST_F(AlgorithmRegistryTest, Clear_RemovesAllAlgorithms) {
    AlgorithmInfo info;
    info.name = "to-be-cleared";
    info.execute = TestExecuteFunc;
    AlgorithmRegistry::Instance().Register("to-be-cleared", info);
    
    EXPECT_TRUE(AlgorithmRegistry::Instance().HasAlgorithm("to-be-cleared"));
    
    AlgorithmRegistry::Instance().Clear();
    
    EXPECT_FALSE(AlgorithmRegistry::Instance().HasAlgorithm("to-be-cleared"));
    EXPECT_TRUE(AlgorithmRegistry::Instance().ListAlgorithms().empty());
}

}  // namespace
}  // namespace dcp

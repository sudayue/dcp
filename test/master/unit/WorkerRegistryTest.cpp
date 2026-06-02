/**
 * @file WorkerRegistryTest.cpp
 * @brief WorkerRegistry 单元测试
 */

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "service/WorkerRegistry.h"

namespace dcp {
namespace {

class WorkerRegistryTest : public ::testing::Test {
protected:
    void SetUp() override {
        m_tempDir = std::filesystem::temp_directory_path() / "dcp_wr_test";
        std::filesystem::create_directories(m_tempDir);
        m_workerListPath = (m_tempDir / "workers.list").string();
        // 创建空的 workers.list 文件
        std::ofstream ofs(m_workerListPath);
        ofs << "# test\n";
    }

    void TearDown() override {
        std::filesystem::remove_all(m_tempDir);
    }

    std::filesystem::path m_tempDir;
    std::string m_workerListPath;
};

TEST_F(WorkerRegistryTest, RegisterAndUnregister) {
    WorkerRegistry registry(m_workerListPath);

    std::vector<std::string> algos = {"algo-a", "algo-b"};
    EXPECT_TRUE(registry.Register("127.0.0.1:9001", algos));
    EXPECT_EQ(1u, registry.GetWorkerCount());
    EXPECT_TRUE(registry.HasAlgorithm("algo-a"));
    EXPECT_TRUE(registry.HasAlgorithm("algo-b"));
    EXPECT_FALSE(registry.HasAlgorithm("algo-c"));

    EXPECT_TRUE(registry.Unregister("127.0.0.1:9001"));
    EXPECT_EQ(0u, registry.GetWorkerCount());
}

TEST_F(WorkerRegistryTest, RejectUnsafeAlgorithmName) {
    WorkerRegistry registry(m_workerListPath);

    // 包含非法字符的算法名应被拒绝
    std::vector<std::string> badAlgos = {"bad algo", "x/y", "a@b"};
    EXPECT_FALSE(registry.Register("127.0.0.1:9001", badAlgos));
    EXPECT_EQ(0u, registry.GetWorkerCount());
}

TEST_F(WorkerRegistryTest, ListAlgorithms) {
    WorkerRegistry registry(m_workerListPath);

    std::vector<std::string> algos1 = {"algo-a", "algo-b"};
    ASSERT_TRUE(registry.Register("127.0.0.1:9001", algos1));
    std::vector<std::string> algos2 = {"algo-b", "algo-c"};
    ASSERT_TRUE(registry.Register("127.0.0.1:9002", algos2));

    auto result = registry.ListAlgorithms();
    EXPECT_EQ(3u, result.size());
    EXPECT_EQ(2u, registry.GetWorkerCount());
}

TEST_F(WorkerRegistryTest, UnregisterNonexistent) {
    WorkerRegistry registry(m_workerListPath);

    // 不存在的 Worker 注销应返回 false
    EXPECT_FALSE(registry.Unregister("127.0.0.1:9999"));
}

TEST_F(WorkerRegistryTest, DuplicateRegisterIsIdempotent) {
    WorkerRegistry registry(m_workerListPath);

    std::vector<std::string> algos = {"algo-a"};
    EXPECT_TRUE(registry.Register("127.0.0.1:9001", algos));
    // 重复注册同一 endpoint
    EXPECT_TRUE(registry.Register("127.0.0.1:9001", algos));
    EXPECT_EQ(1u, registry.GetWorkerCount());
}

TEST_F(WorkerRegistryTest, EmptyWorkerListPath) {
    // 空路径 = 本地模式，Register / Unregister 不应操作文件
    WorkerRegistry registry("");

    std::vector<std::string> algos = {"algo-a"};
    EXPECT_TRUE(registry.Register("127.0.0.1:9001", algos));
    EXPECT_EQ(1u, registry.GetWorkerCount());
    EXPECT_TRUE(registry.Unregister("127.0.0.1:9001"));
    EXPECT_EQ(0u, registry.GetWorkerCount());
}

}  // namespace
}  // namespace dcp

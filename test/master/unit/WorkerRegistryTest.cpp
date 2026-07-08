/**
 * @file WorkerRegistryTest.cpp
 * @brief WorkerRegistry 单元测试
 */

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#include <gtest/gtest.h>
#include "Service/WorkerRegistry.h"

namespace fs = std::filesystem;

namespace dcp {
namespace {

class WorkerRegistryTest : public ::testing::Test {
protected:
    void SetUp() override {
        m_tempDir = fs::temp_directory_path() / "dcp_wr_test";
        fs::create_directories(m_tempDir);
        m_workerListPath = (m_tempDir / "workers.list").string();
        // 创建空的 workers.list 文件
        std::ofstream ofs(m_workerListPath);
        ofs << "# test\n";
    }

    void TearDown() override {
        fs::remove_all(m_tempDir);
    }

    fs::path m_tempDir;
    std::string m_workerListPath;
};

TEST_F(WorkerRegistryTest, RegisterAndUnregister) {
    WorkerRegistry registry(m_workerListPath);

    EXPECT_TRUE(registry.Register("127.0.0.1:9001"));
    EXPECT_EQ(1u, registry.GetWorkerCount());
    EXPECT_TRUE(registry.HasWorker("127.0.0.1:9001"));

    EXPECT_TRUE(registry.Unregister("127.0.0.1:9001"));
    EXPECT_EQ(0u, registry.GetWorkerCount());
}

TEST_F(WorkerRegistryTest, UpdateAlgorithmsPopulatesList) {
    WorkerRegistry registry(m_workerListPath);

    ASSERT_TRUE(registry.Register("127.0.0.1:9001"));
    registry.UpdateAlgorithms("127.0.0.1:9001", {"algo-a", "algo-b"});

    // 未上报算法的 Worker 不贡献算法
    ASSERT_TRUE(registry.Register("127.0.0.1:9002"));

    auto result = registry.ListAlgorithms();
    EXPECT_EQ(2u, result.size());
}

TEST_F(WorkerRegistryTest, ListAlgorithmsAggregatesAcrossWorkers) {
    WorkerRegistry registry(m_workerListPath);

    ASSERT_TRUE(registry.Register("127.0.0.1:9001"));
    registry.UpdateAlgorithms("127.0.0.1:9001", {"algo-a", "algo-b"});
    ASSERT_TRUE(registry.Register("127.0.0.1:9002"));
    registry.UpdateAlgorithms("127.0.0.1:9002", {"algo-b", "algo-c"});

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

    EXPECT_TRUE(registry.Register("127.0.0.1:9001"));
    // 重复注册同一 endpoint 仍成功，计数不变
    EXPECT_TRUE(registry.Register("127.0.0.1:9001"));
    EXPECT_EQ(1u, registry.GetWorkerCount());
}

TEST_F(WorkerRegistryTest, ReRegisterClearsStaleAlgorithms) {
    // Worker 崩溃重启未干净 Unregister 时，同一 endpoint 重新 Register 应清空旧算法，
    // 避免在插件重新 RegisterModel 之前 ListAlgorithms 返回陈旧算法。
    WorkerRegistry registry(m_workerListPath);

    ASSERT_TRUE(registry.Register("127.0.0.1:9001"));
    registry.UpdateAlgorithms("127.0.0.1:9001", {"algo-a", "algo-b"});
    ASSERT_EQ(2u, registry.ListAlgorithms().size());

    // 重复 Register 视为该 Worker 状态重置，算法列表清空
    ASSERT_TRUE(registry.Register("127.0.0.1:9001"));
    EXPECT_TRUE(registry.ListAlgorithms().empty());
}

TEST_F(WorkerRegistryTest, EmptyWorkerListPath) {
    // 空路径 = 本地模式，Register / Unregister 不应操作文件
    WorkerRegistry registry("");

    EXPECT_TRUE(registry.Register("127.0.0.1:9001"));
    EXPECT_EQ(1u, registry.GetWorkerCount());
    EXPECT_TRUE(registry.Unregister("127.0.0.1:9001"));
    EXPECT_EQ(0u, registry.GetWorkerCount());
}

}  // namespace
}  // namespace dcp

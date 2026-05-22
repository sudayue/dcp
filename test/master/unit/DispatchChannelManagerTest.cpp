/**
 * @file DispatchChannelManagerTest.cpp
 * @brief Channel 管理器单元测试
 */

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "service/DispatchChannelManager.h"
#include "service/FileWorkerRegistry.h"

namespace dcp {
namespace {

class DispatchChannelManagerTest : public ::testing::Test {
protected:
    void SetUp() override {
        m_tempDir = std::filesystem::temp_directory_path() / "dcp_dcm_test";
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

TEST_F(DispatchChannelManagerTest, InitDefaultChannelSuccess) {
    FileWorkerRegistry registry(m_workerListPath);
    DispatchChannelOptions opts;
    DispatchChannelManager mgr(opts, &registry);

    EXPECT_TRUE(mgr.InitDefaultChannel(m_workerListPath, "rr"));
}

TEST_F(DispatchChannelManagerTest, GetChannelForAlgorithmFallsBackToDefault) {
    FileWorkerRegistry registry(m_workerListPath);
    DispatchChannelOptions opts;
    DispatchChannelManager mgr(opts, &registry);

    ASSERT_TRUE(mgr.InitDefaultChannel(m_workerListPath, "rr"));

    // 不存在的算法应该回退到默认 Channel
    auto* channel = mgr.GetChannelForAlgorithm("nonexistent-algorithm");
    EXPECT_NE(nullptr, channel);
}

TEST_F(DispatchChannelManagerTest, GetNamingServiceUrlForDefault) {
    FileWorkerRegistry registry(m_workerListPath);
    EXPECT_EQ("file://" + m_workerListPath, registry.GetNamingServiceUrl(""));
}

TEST_F(DispatchChannelManagerTest, GetNamingServiceUrlForAlgorithm) {
    FileWorkerRegistry registry(m_workerListPath);
    std::string expected = "file://" + m_tempDir.string() + "/workers.test-algo.list";
    EXPECT_EQ(expected, registry.GetNamingServiceUrl("test-algo"));
}

TEST_F(DispatchChannelManagerTest, WorkerRegistryRegisterUnregister) {
    FileWorkerRegistry registry(m_workerListPath);

    std::vector<std::string> algos = {"algo-a", "algo-b"};
    EXPECT_TRUE(registry.Register("127.0.0.1:9001", algos));
    EXPECT_EQ(1u, registry.GetWorkerCount());
    EXPECT_TRUE(registry.HasAlgorithm("algo-a"));
    EXPECT_TRUE(registry.HasAlgorithm("algo-b"));
    EXPECT_FALSE(registry.HasAlgorithm("algo-c"));

    EXPECT_TRUE(registry.Unregister("127.0.0.1:9001"));
    EXPECT_EQ(0u, registry.GetWorkerCount());
}

}  // namespace
}  // namespace dcp

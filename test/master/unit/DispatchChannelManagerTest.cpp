/**
 * @file DispatchChannelManagerTest.cpp
 * @brief Channel 管理器单元测试
 */

#include <filesystem>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

#include "service/DispatchChannelManager.h"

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
    DispatchChannelOptions opts;
    DispatchChannelManager mgr(opts);

    EXPECT_TRUE(mgr.InitDefaultChannel(m_workerListPath, "rr"));
}

TEST_F(DispatchChannelManagerTest, GetChannelForAlgorithmReturnsDefault) {
    DispatchChannelOptions opts;
    DispatchChannelManager mgr(opts);

    ASSERT_TRUE(mgr.InitDefaultChannel(m_workerListPath, "rr"));

    // 所有算法统一返回默认 Channel
    auto* channel = mgr.GetChannelForAlgorithm("any-algorithm");
    EXPECT_NE(nullptr, channel);
}

}  // namespace
}  // namespace dcp

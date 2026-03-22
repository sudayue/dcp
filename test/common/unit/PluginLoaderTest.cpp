/**
 * @file PluginLoaderTest.cpp
 * @brief PluginLoader 插件加载器单元测试
 *
 * 测试插件加载器的核心功能，包括：
 * - 目录扫描与加载（空目录、不存在目录）
 * - HasPlugin / ListAlgorithms
 * - Compute 在无插件时的行为
 */

#include <gtest/gtest.h>
#include "plugin/PluginLoader.h"
#include <filesystem>
#include <fstream>
#include <string>

namespace dcp {

// ==================== LoadFromDirectory 测试 ====================

TEST(PluginLoaderTest, LoadFromDirectory_NonExistentDir) {
    PluginLoader loader;
    EXPECT_FALSE(loader.LoadFromDirectory("/nonexistent/path/plugins"));
}

TEST(PluginLoaderTest, LoadFromDirectory_EmptyDir) {
    auto tmpDir = std::filesystem::temp_directory_path() / "dcp_plugin_loader_empty_test";
    std::error_code ec;
    std::filesystem::create_directories(tmpDir, ec);
    ASSERT_TRUE(std::filesystem::exists(tmpDir));

    PluginLoader loader;
    EXPECT_FALSE(loader.LoadFromDirectory(tmpDir.string()));

    std::filesystem::remove_all(tmpDir, ec);
}

TEST(PluginLoaderTest, LoadFromDirectory_FileNotDir) {
    auto tmpFile = std::filesystem::temp_directory_path() / "dcp_plugin_loader_file.txt";
    std::ofstream(tmpFile) << "not a directory";
    ASSERT_TRUE(std::filesystem::exists(tmpFile));

    PluginLoader loader;
    EXPECT_FALSE(loader.LoadFromDirectory(tmpFile.string()));

    std::filesystem::remove(tmpFile);
}

// ==================== 空加载器行为测试 ====================

TEST(PluginLoaderTest, HasPlugin_WhenEmpty) {
    PluginLoader loader;
    EXPECT_FALSE(loader.HasPlugin("bellhop-tl"));
    EXPECT_FALSE(loader.HasPlugin(""));
}

TEST(PluginLoaderTest, ListAlgorithms_WhenEmpty) {
    PluginLoader loader;
    auto list = loader.ListAlgorithms();
    EXPECT_TRUE(list.empty());
}

TEST(PluginLoaderTest, Compute_PluginNotFound) {
    PluginLoader loader;
    std::string output;
    int rc = loader.Compute("bellhop-tl", "{}", output);
    EXPECT_EQ(rc, -1);
    EXPECT_TRUE(output.empty());
}

// ==================== GetResultExtension 默认值测试 ====================

TEST(PluginLoaderTest, GetResultExtension_PluginNotFound_ReturnsDefault) {
    PluginLoader loader;
    // 未加载任何插件时，返回框架默认扩展名
    EXPECT_EQ(loader.GetResultExtension("bellhop-tl"), ".json");
    EXPECT_EQ(loader.GetResultExtension("unknown"), ".json");
    EXPECT_EQ(loader.GetResultExtension(""), ".json");
}

}  // namespace dcp

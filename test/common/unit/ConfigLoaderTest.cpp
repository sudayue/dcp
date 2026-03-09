/**
 * @file ConfigLoaderTest.cpp
 * @brief ConfigLoader 配置加载器单元测试
 *
 * 测试配置文件加载默认配置功能。
 */

#include <gtest/gtest.h>
#include "config/ConfigLoader.h"

namespace dcp {

// ==================== ManagerConfig 默认值测试 ====================

TEST(ConfigLoaderTest, ManagerConfig_DefaultValues) {
    ManagerConfig config = ConfigLoader::LoadManagerConfig("");

    // 默认值检查
    EXPECT_EQ(config.manager.listen, "0.0.0.0:8710");
    EXPECT_EQ(config.manager.output_dir, "./outputs");
    EXPECT_EQ(config.manager.retention_hours, 24);
    EXPECT_EQ(config.logging.level, "INFO");
    EXPECT_EQ(config.logging.dir, "./logs");
}

// ==================== WorkerConfig 默认值测试 ====================

TEST(ConfigLoaderTest, WorkerConfig_DefaultValues) {
    WorkerConfig config = ConfigLoader::LoadWorkerConfig("");

    // 默认值检查
    EXPECT_EQ(config.worker.endpoint, "127.0.0.1:8720");
    EXPECT_EQ(config.manager.address, "127.0.0.1:8710");
    EXPECT_EQ(config.logging.level, "INFO");
    EXPECT_EQ(config.logging.dir, "./logs");
}

}  // namespace dcp

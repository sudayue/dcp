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
    EXPECT_EQ(config.store.type, "memory");
    EXPECT_EQ(config.store.db_path, "/var/lib/dcp/dcp.db");
    EXPECT_EQ(config.heartbeat.interval_sec, 5);
    EXPECT_EQ(config.heartbeat.timeout_ms, 15000);
    EXPECT_EQ(config.lease.timeout_ms, 60000);
    EXPECT_EQ(config.retry.max_retry, 5);
    EXPECT_EQ(config.retry.intervals_ms.size(), 5);
    EXPECT_EQ(config.logging.level, "INFO");
    EXPECT_EQ(config.logging.dir, "./logs");
    EXPECT_EQ(config.logging.bufsecs, 30);
    EXPECT_EQ(config.logging.max_log_size, 100);
}

// ==================== WorkerConfig 默认值测试 ====================

TEST(ConfigLoaderTest, WorkerConfig_DefaultValues) {
    WorkerConfig config = ConfigLoader::LoadWorkerConfig("");

    // 默认值检查
    EXPECT_EQ(config.worker.endpoint, "127.0.0.1:8720");
    EXPECT_EQ(config.worker.version, "v1");
    EXPECT_EQ(config.manager.address, "127.0.0.1:8710");
    EXPECT_EQ(config.execution.max_concurrency, 4);
    EXPECT_EQ(config.execution.idle_sleep_ms, 500);
    // 注意：poll_max_task_count 已移除，任务通过 Manager 主动推送（Push 模式）
    EXPECT_EQ(config.bellhop.output_dir, "./outputs");
    EXPECT_EQ(config.bellhop.num_threads, 1);
    EXPECT_EQ(config.logging.level, "INFO");
    EXPECT_EQ(config.logging.dir, "./logs");
    EXPECT_EQ(config.logging.bufsecs, 30);
    EXPECT_EQ(config.logging.max_log_size, 100);
}

}  // namespace dcp

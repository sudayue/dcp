#include <filesystem>
#include <fstream>
#include <stdexcept>

#include <gtest/gtest.h>

#include "App/MasterConfig.h"

namespace dcp {
namespace {

TEST(MasterConfigTest, BuildsTypedOptionsAndRejectsInvalidPort)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_master_config_test.yaml";
    {
        std::ofstream output(path);
        output << "master:\n"
                  "  port: 9000\n"
                  "  worker_control_port: 9001\n"
                  "  worker_directory:\n"
                  "    snapshot_ttl_ms: 12000\n"
                  "    first_snapshot_grace_period_ms: 13000\n"
                  "  job_registry:\n"
                  "    terminal_retention_ms: 14000\n"
                  "    max_terminal_jobs: 15\n"
                  "    max_result_bytes_per_job: 16\n"
                  "    max_total_result_bytes: 32\n"
                  "    cleanup_batch_size: 17\n"
                  "  job_executor:\n"
                  "    worker_threads: 3\n"
                  "    queue_capacity: 18\n";
    }
    const MasterProcessConfig config = LoadMasterProcessConfig(path);
    EXPECT_EQ(9000, config.appOptions.port);
    EXPECT_EQ(9001, config.appOptions.workerControlPort);
    EXPECT_EQ(std::chrono::milliseconds(12000), config.appOptions.masterConfig.workerService.snapshotTtl);
    EXPECT_EQ(std::chrono::milliseconds(13000), config.appOptions.masterConfig.workerService.firstSnapshotGracePeriod);
    EXPECT_EQ(std::chrono::milliseconds(14000), config.appOptions.masterConfig.jobRegistry.terminalRetention);
    EXPECT_EQ(15U, config.appOptions.masterConfig.jobRegistry.maxTerminalJobs);
    EXPECT_EQ(16U, config.appOptions.masterConfig.jobRegistry.maxResultBytesPerJob);
    EXPECT_EQ(32U, config.appOptions.masterConfig.jobRegistry.maxTotalResultBytes);
    EXPECT_EQ(17U, config.appOptions.masterConfig.jobRegistry.cleanupBatchSize);
    EXPECT_EQ(3U, config.appOptions.masterConfig.jobService.executor.workerThreads);
    EXPECT_EQ(18U, config.appOptions.masterConfig.jobService.executor.queueCapacity);
    EXPECT_EQ(std::filesystem::path(kDefaultRuntimeDbPath), config.appOptions.masterConfig.runtimeDb.dbPath);
    EXPECT_EQ("master", config.appOptions.masterConfig.runtimeDb.mode);

    {
        std::ofstream output(path);
        output << "master:\n  port: 0\n";
    }
    EXPECT_THROW(LoadMasterProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(MasterConfigTest, RejectsInvalidRetentionAndResultBudgetBoundaries)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_master_config_limits_test.yaml";
    {
        std::ofstream output(path);
        output << "master:\n  worker_directory:\n    snapshot_ttl_ms: 0\n";
    }
    EXPECT_THROW(LoadMasterProcessConfig(path), std::runtime_error);

    {
        std::ofstream output(path);
        output << "master:\n"
                  "  job_registry:\n"
                  "    max_result_bytes_per_job: 64\n"
                  "    max_total_result_bytes: 32\n";
    }
    EXPECT_THROW(LoadMasterProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(MasterConfigTest, UsesAppDefaultsWhenFieldsAreMissing)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_master_config_defaults_test.yaml";
    {
        std::ofstream output(path);
        output << "{}\n";
    }

    const MasterProcessConfig config = LoadMasterProcessConfig(path);
    const MasterAppOptions directOptions;

    EXPECT_EQ(directOptions.port, config.appOptions.port);
    EXPECT_EQ(directOptions.workerControlPort, config.appOptions.workerControlPort);
    std::filesystem::remove(path);
}

TEST(MasterConfigTest, LoadsAuthoritativeRuntimeDbPath)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_master_runtime_db_config_test.yaml";
    {
        std::ofstream output(path);
        output << "master:\n"
                  "  runtime_db:\n"
                  "    path: /tmp/dcp-master-runtime.db\n";
    }

    const MasterProcessConfig config = LoadMasterProcessConfig(path);
    EXPECT_EQ(std::filesystem::path("/tmp/dcp-master-runtime.db"), config.appOptions.masterConfig.runtimeDb.dbPath);
    EXPECT_EQ("master", config.appOptions.masterConfig.runtimeDb.mode);
    std::filesystem::remove(path);
}

TEST(MasterConfigTest, RejectsYamlTypeError)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_master_config_type_test.yaml";
    {
        std::ofstream output(path);
        output << "master:\n  port: invalid\n";
    }

    EXPECT_THROW(LoadMasterProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

}  // namespace
}  // namespace dcp

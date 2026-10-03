#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>
#include <unistd.h>

#include "App/MasterConfig.h"

namespace dcp {
namespace {
class MasterConfigTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_path = std::filesystem::temp_directory_path() / ("dcp-master-config-" + std::to_string(getpid()) + ".yaml");
    }
    void TearDown() override { std::filesystem::remove(m_path); }
    MasterProcessConfig Load(const std::string& yaml)
    {
        {
            std::ofstream output(m_path);
            output << yaml;
        }
        return LoadMasterProcessConfig(m_path);
    }
    std::filesystem::path m_path;
};
TEST_F(MasterConfigTest, LoadsExplicitRetentionStoreAndQueueBudgets)
{
    const auto config = Load(
        "master:\n  port: 9000\n  worker_control_port: 9001\n"
        "  job_registry:\n    result_retention_ms: 14000\n    failure_retention_ms: 12000\n"
        "    tombstone_retention_ms: 15000\n    max_admitted_jobs: 15\n    cleanup_batch_size: 17\n"
        "  result_store:\n    directory: /tmp/results\n    max_result_bytes: 16\n"
        "    max_total_bytes: 32\n    max_downloads: 2\n"
        "  job_executor:\n    max_inflight: 3\n    queue_capacity: 18\n");
    const auto& init = config.appOptions.masterConfig;
    EXPECT_EQ(config.appOptions.port, 9000);
    EXPECT_EQ(init.jobRegistry.resultRetention, std::chrono::milliseconds(14000));
    EXPECT_EQ(init.jobRegistry.failureRetention, std::chrono::milliseconds(12000));
    EXPECT_EQ(init.jobRegistry.tombstoneRetention, std::chrono::milliseconds(15000));
    EXPECT_EQ(init.jobRegistry.maxAdmittedJobs, 15U);
    EXPECT_EQ(init.resultStore.directory, "/tmp/results");
    EXPECT_EQ(init.resultStore.maxResultBytes, 16U);
    EXPECT_EQ(init.resultStore.maxTotalBytes, 32U);
    EXPECT_EQ(init.jobService.executor.maxInflight, 3U);
    EXPECT_EQ(init.jobService.executor.queueCapacity, 18U);
}
TEST_F(MasterConfigTest, RequiresExplicitPositiveRetentionAndResultDirectory)
{
    EXPECT_THROW(Load("{}\n"), std::runtime_error);
    EXPECT_THROW(Load("master:\n  job_registry:\n    result_retention_ms: 1000\n"), std::runtime_error);
    EXPECT_THROW(Load("master:\n  result_store:\n    directory: /tmp/results\n"), std::runtime_error);
    EXPECT_THROW(Load("master:\n  job_registry:\n    result_retention_ms: 0\n"
                      "  result_store:\n    directory: /tmp/results\n"),
                 std::runtime_error);
}
TEST_F(MasterConfigTest, UsesProductionDefaultsForOptionalLimits)
{
    const auto config = Load(
        "master:\n  job_registry:\n    result_retention_ms: 1000\n"
        "  result_store:\n    directory: /tmp/results\n");
    const MasterAppOptions defaults;
    EXPECT_EQ(config.appOptions.port, defaults.port);
    EXPECT_EQ(config.appOptions.http.workerThreads, defaults.http.workerThreads);
    EXPECT_EQ(config.appOptions.masterConfig.jobService.executor.maxInflight,
              defaults.masterConfig.jobService.executor.maxInflight);
    EXPECT_EQ(config.appOptions.masterConfig.resultStore.maxTotalBytes,
              defaults.masterConfig.resultStore.maxTotalBytes);
}
TEST_F(MasterConfigTest, RejectsInconsistentOrUnboundedResourceLimits)
{
    const std::string required =
        "  job_registry:\n    result_retention_ms: 1000\n"
        "  result_store:\n    directory: /tmp/results\n";
    for (const auto* fields : {"  port: 0\n", "  worker_control_port: 8710\n",
                               "  max_payload_bytes: 4096\n  job_executor:\n    queue_max_payload_bytes: 1024\n",
                               "  http:\n    payload_max_bytes: 1024\n", "  http:\n    max_queued_requests: 0\n",
                               "  job_executor:\n    max_inflight: 0\n"}) {
        EXPECT_THROW(Load("master:\n" + required + fields), std::runtime_error) << fields;
    }
    EXPECT_THROW(Load("master:\n  job_registry:\n    result_retention_ms: 31536000001\n"
                      "  result_store:\n    directory: /tmp/results\n"),
                 std::runtime_error);
    EXPECT_THROW(Load("master:\n  job_registry:\n    result_retention_ms: 1000\n"
                      "  result_store:\n    directory: /tmp/results\n    max_total_bytes: 32\n"
                      "    max_result_bytes: 64\n"),
                 std::runtime_error);
}
TEST_F(MasterConfigTest, RejectsRemovedConfigurationEvenWhenNull)
{
    const std::string required =
        "master:\n  job_registry:\n    result_retention_ms: 1000\n"
        "  result_store:\n    directory: /tmp/results\n";
    EXPECT_THROW(Load(required + "  max_inflight_calculations: null\n"), std::runtime_error);
    EXPECT_THROW(Load(required + "  job_executor:\n    worker_threads: 4\n"), std::runtime_error);
}
TEST_F(MasterConfigTest, RejectsYamlTypeErrorAndLoadsAuthoritativeProjectionPath)
{
    const std::string required =
        "master:\n  job_registry:\n    result_retention_ms: 1000\n"
        "  result_store:\n    directory: /tmp/results\n";
    EXPECT_THROW(Load(required + "  port: invalid\n"), std::runtime_error);
    const auto config = Load(required + "  runtime_db:\n    path: /tmp/runtime.db\n");
    EXPECT_EQ(config.appOptions.masterConfig.runtimeDb.dbPath, "/tmp/runtime.db");
    EXPECT_EQ(config.appOptions.masterConfig.runtimeDb.mode, "master");
}
}  // namespace
}  // namespace dcp

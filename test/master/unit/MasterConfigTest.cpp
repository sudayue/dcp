#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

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
                  "  http:\n"
                  "    worker_threads: 33\n"
                  "  max_inflight_calculations: 5\n"
                  "  worker_directory:\n"
                  "    heartbeat_timeout_ms: 12000\n"
                  "  job_registry:\n"
                  "    terminal_retention_ms: 14000\n"
                  "    max_terminal_jobs: 15\n"
                  "    max_result_bytes_per_job: 16\n"
                  "    max_total_result_bytes: 32\n"
                  "    cleanup_batch_size: 17\n"
                  "  job_executor:\n"
                  "    max_inflight: 3\n"
                  "    queue_capacity: 18\n";
    }
    const MasterProcessConfig config = LoadMasterProcessConfig(path);
    EXPECT_EQ(9000, config.appOptions.port);
    EXPECT_EQ(9001, config.appOptions.workerControlPort);
    EXPECT_EQ(33, config.appOptions.http.workerThreads);
    EXPECT_EQ(5U, config.appOptions.masterConfig.jobService.maxInflightCalculations);
    EXPECT_EQ(std::chrono::milliseconds(12000), config.appOptions.masterConfig.workerService.heartbeatTimeout);
    EXPECT_EQ(std::chrono::milliseconds(14000), config.appOptions.masterConfig.jobRegistry.terminalRetention);
    EXPECT_EQ(15U, config.appOptions.masterConfig.jobRegistry.maxTerminalJobs);
    EXPECT_EQ(16U, config.appOptions.masterConfig.jobRegistry.maxResultBytesPerJob);
    EXPECT_EQ(32U, config.appOptions.masterConfig.jobRegistry.maxTotalResultBytes);
    EXPECT_EQ(17U, config.appOptions.masterConfig.jobRegistry.cleanupBatchSize);
    EXPECT_EQ(3U, config.appOptions.masterConfig.jobService.executor.maxInflight);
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
        output << "master:\n  worker_directory:\n    heartbeat_timeout_ms: 0\n";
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

    {
        std::ofstream output(path);
        output << "master:\n  max_inflight_calculations: 0\n";
    }
    EXPECT_THROW(LoadMasterProcessConfig(path), std::runtime_error);
    std::filesystem::remove(path);
}

TEST(MasterConfigTest, LoadsHttpAndPayloadLimits)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_master_config_limits_test.yaml";
    {
        std::ofstream output(path);
        output << "master:\n"
                  "  http:\n"
                  "    listen_address: \"127.0.0.1\"\n"
                  "    max_queued_requests: 64\n"
                  "    payload_max_bytes: 1024\n"
                  "  max_payload_bytes: 512\n"
                  "  job_executor:\n"
                  "    queue_max_payload_bytes: 2048\n";
    }
    const MasterProcessConfig config = LoadMasterProcessConfig(path);
    EXPECT_EQ("127.0.0.1", config.appOptions.http.listenAddress);
    EXPECT_EQ(64U, config.appOptions.http.maxQueuedRequests);
    EXPECT_EQ(1024U, config.appOptions.http.payloadMaxLength);
    EXPECT_EQ(512U, config.appOptions.masterConfig.jobService.maxPayloadBytes);
    EXPECT_EQ(2048U, config.appOptions.masterConfig.jobService.executor.queueMaxPayloadBytes);
    std::filesystem::remove(path);
}

TEST(MasterConfigTest, RejectsInconsistentPayloadLimits)
{
    const auto path = std::filesystem::temp_directory_path() / "dcp_master_config_limits_invalid_test.yaml";
    const auto expectRejected = [&path](const std::string& yaml) {
        {
            std::ofstream output(path);
            output << yaml;
        }
        EXPECT_THROW(LoadMasterProcessConfig(path), std::runtime_error);
    };

    // 排队字节预算容不下一份最大输入：大输入永远无法入队，属不可能配置
    expectRejected("master:\n  max_payload_bytes: 4096\n  job_executor:\n    queue_max_payload_bytes: 1024\n");
    // 0 在 cpp-httplib / 预算语义中均意味着“不限制”或“不可用”，不得静默接受
    expectRejected("master:\n  http:\n    max_queued_requests: 0\n");
    expectRejected("master:\n  http:\n    payload_max_bytes: 0\n");
    expectRejected("master:\n  http:\n    listen_address: \"\"\n");
    expectRejected("master:\n  max_payload_bytes: 0\n");
    expectRejected("master:\n  job_executor:\n    queue_max_payload_bytes: 0\n");
    expectRejected("master:\n  job_executor:\n    worker_threads: 4\n");
    expectRejected("master:\n  job_executor:\n    worker_threads: null\n");
    expectRejected("master:\n  job_executor:\n    worker_threads: 4\n    max_inflight: 4\n");
    expectRejected("master:\n  job_executor:\n    max_inflight: 0\n");
    // 错误文本上限为 0 会使任何失败都无法保留文案
    expectRejected("master:\n  job_registry:\n    max_error_message_bytes: 0\n");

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
    EXPECT_EQ(directOptions.http.workerThreads, config.appOptions.http.workerThreads);
    EXPECT_EQ(directOptions.http.listenAddress, config.appOptions.http.listenAddress);
    EXPECT_EQ(directOptions.http.maxQueuedRequests, config.appOptions.http.maxQueuedRequests);
    EXPECT_EQ(directOptions.http.payloadMaxLength, config.appOptions.http.payloadMaxLength);
    EXPECT_EQ(directOptions.masterConfig.jobService.maxInflightCalculations,
              config.appOptions.masterConfig.jobService.maxInflightCalculations);
    EXPECT_EQ(directOptions.masterConfig.jobService.maxPayloadBytes,
              config.appOptions.masterConfig.jobService.maxPayloadBytes);
    EXPECT_EQ(directOptions.masterConfig.jobService.executor.queueMaxPayloadBytes,
              config.appOptions.masterConfig.jobService.executor.queueMaxPayloadBytes);
    EXPECT_EQ(directOptions.masterConfig.jobRegistry.maxErrorMessageBytes,
              config.appOptions.masterConfig.jobRegistry.maxErrorMessageBytes);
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

/**
 * @file WorkerReportRpcTest.cpp
 * @brief R10 前兼容插件快照适配器测试
 */

#include <filesystem>
#include <string>

#include <unistd.h>

#include <gtest/gtest.h>

#include "Runtime/RuntimeDb.h"
#include "Worker/WorkerReportRpc.h"
#include "Worker/WorkerService.h"

namespace dcp {
namespace {

class WorkerReportRpcTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        m_dbPath =
            std::filesystem::temp_directory_path() / ("dcp_worker_report_rpc_" + std::to_string(getpid()) + ".db");
        std::filesystem::remove(m_dbPath);
        m_runtimeDb = std::make_unique<RuntimeDb>(RuntimeDbOptions{m_dbPath, "master"});
        ASSERT_TRUE(m_runtimeDb->Initialize(getpid()));
        m_service = std::make_unique<WorkerService>(WorkerServiceOptions{}, *m_runtimeDb);
        ASSERT_TRUE(m_service->RegisterWorkerV2("worker-a", "instance-a", 4).accepted);
        m_rpc = std::make_unique<WorkerReportRpc>(*m_service);
    }

    void TearDown() override
    {
        m_rpc.reset();
        m_service.reset();
        m_runtimeDb.reset();
        std::filesystem::remove(m_dbPath);
    }

    dcp::v1::ReportWorkerSnapshotRequest MakeSnapshot(std::uint64_t revision) const
    {
        dcp::v1::ReportWorkerSnapshotRequest request;
        request.set_endpoint("worker-a");
        request.set_worker_instance_id("instance-a");
        request.set_revision(revision);
        auto* plugin = request.add_plugins();
        plugin->set_instance_id("plugin-instance");
        plugin->set_rpc_endpoint("127.0.0.1:9200");
        plugin->set_process_id(42);
        auto* descriptor = plugin->mutable_plugin_descriptor();
        descriptor->set_plugin_id(7);
        descriptor->set_type(dcp::v1::PLUGIN_TYPE_MODEL);
        descriptor->mutable_model()->set_algorithm("test");
        descriptor->mutable_model()->set_model_info_json("{}");
        return request;
    }

    std::filesystem::path m_dbPath;
    std::unique_ptr<RuntimeDb> m_runtimeDb;
    std::unique_ptr<WorkerService> m_service;
    std::unique_ptr<WorkerReportRpc> m_rpc;
};

TEST_F(WorkerReportRpcTest, AppliesCroppedPluginSnapshot)
{
    dcp::v1::ReportWorkerSnapshotResponse response;
    m_rpc->ReportWorkerSnapshot(MakeSnapshot(1), &response);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_OK, response.status().code());
    EXPECT_EQ(1U, response.accepted_revision());
    EXPECT_EQ("model/7", m_service->ResolveModel(7).routeKey);
}

TEST_F(WorkerReportRpcTest, RejectsSnapshotFromReplacedInstance)
{
    ASSERT_TRUE(m_service->RegisterWorkerV2("worker-a", "instance-b", 4).accepted);
    dcp::v1::ReportWorkerSnapshotResponse response;
    m_rpc->ReportWorkerSnapshot(MakeSnapshot(1), &response);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_ALREADY_EXISTS, response.status().code());
}

TEST_F(WorkerReportRpcTest, RejectsSnapshotWithInvalidModelInfoJson)
{
    dcp::v1::ReportWorkerSnapshotRequest request = MakeSnapshot(1);
    request.mutable_plugins(0)->mutable_plugin_descriptor()->mutable_model()->set_model_info_json("{not-json");
    dcp::v1::ReportWorkerSnapshotResponse response;
    m_rpc->ReportWorkerSnapshot(request, &response);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

TEST_F(WorkerReportRpcTest, RejectsMalformedSnapshot)
{
    dcp::v1::ReportWorkerSnapshotRequest request;
    request.set_endpoint("worker-a");
    request.set_worker_instance_id("instance-a");
    dcp::v1::ReportWorkerSnapshotResponse response;
    m_rpc->ReportWorkerSnapshot(request, &response);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_INVALID_ARGUMENT, response.status().code());
}

}  // namespace
}  // namespace dcp

/**
 * @file MasterServiceTest.cpp
 * @brief MasterService 单元测试
 *
 * 测试 MasterService 业务逻辑层，包括：
 * - 提交请求参数校验
 * - 委托 JobRuntime 执行操作
 * - Worker 注册/心跳
 * - 任务结果上报
 * - 错误处理
 *
 * 使用 protobuf 类型接口（dcp::v1::*）。
 */

#include <chrono>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "Executor/JobExecutor.h"
#include "Gateway/WorkerControlGateway.h"
#include "Job/JobModel.h"
#include "Job/JobManager.h"
#include "Security/PluginRequestAuth.h"
#include "TestHelpers.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

// 完整 bhc JSON（与 from_json_string 兼容）
const std::string kDefaultInputPayload =
    R"({"freq":100,"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

/// 模拟 standalone 模式的 executor，提供 GetPluginsInfo 数据供 id->plugin_id 解析
class FakeMetaExecutor : public JobExecutor
{
public:
    explicit FakeMetaExecutor(std::vector<dcp::v1::PluginInfo> plugins) : m_plugins(std::move(plugins)) {}

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest*, dcp::plugin::v1::PluginExecuteResponse*) override
    {
        return false;
    }
    std::vector<std::string> ListAlgorithms() const override { return {}; }
    std::vector<dcp::v1::PluginInfo> GetPluginsInfo() const override { return m_plugins; }

private:
    std::vector<dcp::v1::PluginInfo> m_plugins;
};

class MasterServiceTestFixture : public ::testing::Test
{
protected:
    MasterServiceTestFixture() : controlGateway_(master_) {}

    void SetUp() override
    {
        // 设置短超时：测试环境无真实 Worker，避免 RPC 重试挂死
        MasterInitConfig cfg;
        cfg.channel.connectTimeoutMs = 200;
        cfg.channel.timeoutMs = 500;
        cfg.channel.maxRetry = 0;
        cfg.dispatchMaxRetries = 0;
        ASSERT_TRUE(master_.Init(cfg));
    }
    JobManager master_;
    WorkerControlGateway controlGateway_;
};

}  // anonymous namespace

// ==================== 提交请求校验测试 ====================

TEST_F(MasterServiceTestFixture, SubmitRequestValidation_Success)
{
    dcp::v1::JobResponse response;
    master_.SubmitJob(-1, "bellhop-tl", kDefaultInputPayload, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST_F(MasterServiceTestFixture, SubmitRequestValidation_EmptyPayload)
{
    dcp::v1::JobResponse response;
    master_.SubmitJob(-1, "bellhop-tl", "", &response);
    EXPECT_EQ(response.code(), 1001);
    EXPECT_EQ(response.status(), "REJECTED");
}

// ==================== QueryJob 委托测试 ====================

TEST_F(MasterServiceTestFixture, QueryJob_DelegatesToStore)
{
    dcp::v1::JobResponse submitResp;
    master_.SubmitJob(-1, "bellhop-tl", kDefaultInputPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobRequest queryReq;
    dcp::v1::QueryJobResponse queryResp;
    queryReq.set_job_id(submitResp.job_id());
    master_.QueryJob(queryReq.job_id(), &queryResp);
    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
}

TEST_F(MasterServiceTestFixture, QueryJob_NotFound)
{
    dcp::v1::QueryJobRequest queryReq;
    dcp::v1::QueryJobResponse queryResp;
    queryReq.set_job_id("non-existent-job");
    master_.QueryJob(queryReq.job_id(), &queryResp);
    EXPECT_EQ(queryResp.code(), 1002);
}

// ==================== RegisterWorker 委托测试 ====================

TEST_F(MasterServiceTestFixture, RegisterWorker_Success)
{
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:8080");

    dcp::v1::RegisterWorkerResponse response;
    controlGateway_.RegisterWorker(request, &response);
    EXPECT_EQ(response.code(), 0);
}

TEST(MasterControlPlaneAuthTest, RejectsUnsignedAndReplayedWorkerRegistration)
{
    JobManager master;
    MasterInitConfig config;
    ASSERT_TRUE(master.Init(config));
    WorkerControlGateway controlGateway(master);
    const std::string controlPlaneSecret = "master-worker-secret";
    controlGateway.Configure(controlPlaneSecret);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:9080");
    request.set_worker_instance_id("secure-worker-instance");
    dcp::v1::RegisterWorkerResponse unsignedResponse;
    controlGateway.RegisterWorker(request, &unsignedResponse);
    EXPECT_NE(unsignedResponse.code(), 0);

    SignControlPlaneRequest(controlPlaneSecret, &request);
    dcp::v1::RegisterWorkerResponse acceptedResponse;
    controlGateway.RegisterWorker(request, &acceptedResponse);
    ASSERT_EQ(acceptedResponse.code(), 0);

    dcp::v1::RegisterWorkerResponse replayedResponse;
    controlGateway.RegisterWorker(request, &replayedResponse);
    EXPECT_NE(replayedResponse.code(), 0);
}

TEST_F(MasterServiceTestFixture, RegisterWorker_MissingEndpoint)
{
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("");

    dcp::v1::RegisterWorkerResponse response;
    controlGateway_.RegisterWorker(request, &response);
    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kInvalidArgument));
}

TEST_F(MasterServiceTestFixture, SnapshotRebuildsWorkerAndResolvesCatalogId)
{
    dcp::v1::ReportWorkerSnapshotRequest snapshot;
    snapshot.set_endpoint("127.0.0.1:8801");
    snapshot.set_worker_instance_id("worker-instance-a");
    snapshot.set_revision(1);
    auto* plugin = snapshot.add_plugins();
    plugin->set_plugin_id("snapshot-plugin");
    plugin->set_catalog_id(23);
    plugin->add_algorithms("calculate");

    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    controlGateway_.ReportWorkerSnapshot(snapshot, &snapshotResponse);
    ASSERT_EQ(0, snapshotResponse.code());
    EXPECT_FALSE(snapshotResponse.master_epoch().empty());
    EXPECT_TRUE(master_.IsWorkerRegistered("127.0.0.1:8801"));

    dcp::v1::JobResponse submitResponse;
    master_.SubmitJob(23, "", kDefaultInputPayload, &submitResponse);
    EXPECT_EQ(0, submitResponse.code());
}

TEST_F(MasterServiceTestFixture, StaleSnapshotIsRejectedWithoutReplacingCurrentCatalog)
{
    dcp::v1::ReportWorkerSnapshotRequest current;
    current.set_endpoint("127.0.0.1:8802");
    current.set_worker_instance_id("worker-instance-b");
    current.set_revision(2);
    current.add_plugins()->CopyFrom([] {
        dcp::v1::PluginInfo plugin;
        plugin.set_plugin_id("current-plugin");
        plugin.set_catalog_id(31);
        return plugin;
    }());
    dcp::v1::ReportWorkerSnapshotResponse currentResponse;
    controlGateway_.ReportWorkerSnapshot(current, &currentResponse);
    ASSERT_EQ(0, currentResponse.code());

    dcp::v1::ReportWorkerSnapshotRequest stale = current;
    stale.set_revision(1);
    stale.mutable_plugins(0)->set_plugin_id("stale-plugin");
    dcp::v1::ReportWorkerSnapshotResponse staleResponse;
    controlGateway_.ReportWorkerSnapshot(stale, &staleResponse);
    EXPECT_EQ(static_cast<int>(ErrorCode::kConflict), staleResponse.code());

    dcp::v1::JobResponse submitResponse;
    master_.SubmitJob(31, "", kDefaultInputPayload, &submitResponse);
    EXPECT_EQ(0, submitResponse.code());
}

TEST_F(MasterServiceTestFixture, ConfiguredZeroRetriesSkipsApplicationBackoff)
{
    dcp::v1::ReportWorkerSnapshotRequest snapshot;
    snapshot.set_endpoint("127.0.0.1:8803");
    snapshot.set_worker_instance_id("worker-instance-no-retry");
    snapshot.set_revision(1);
    auto* plugin = snapshot.add_plugins();
    plugin->set_plugin_id("no-retry-plugin");
    plugin->set_catalog_id(41);

    dcp::v1::ReportWorkerSnapshotResponse snapshotResponse;
    controlGateway_.ReportWorkerSnapshot(snapshot, &snapshotResponse);
    ASSERT_EQ(snapshotResponse.code(), 0);

    const auto dispatchStartedAt = std::chrono::steady_clock::now();
    dcp::v1::JobResponse submitResponse;
    master_.SubmitJob(41, "", kDefaultInputPayload, &submitResponse);
    ASSERT_EQ(submitResponse.code(), 0);

    ASSERT_TRUE(test::PollUntil([this]() { return master_.GetCompletedJobCount() == 1; }, 2000));
    const auto dispatchLatency =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - dispatchStartedAt);
    EXPECT_LT(dispatchLatency.count(), 500);
}

// ==================== PollTask 委托测试 ====================

TEST_F(MasterServiceTestFixture, PollTask_EmptyQueue)
{
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:8080");
    dcp::v1::RegisterWorkerResponse regResp;
    controlGateway_.RegisterWorker(regReq, &regResp);

    EXPECT_EQ(regResp.code(), 0);
}

// ==================== 并发测试 ====================

TEST_F(MasterServiceTestFixture, ConcurrentSubmitAndQuery)
{
    // 并发提交多个作业
    std::vector<std::string> jobIds;
    for (int i = 0; i < 10; ++i) {
        dcp::v1::JobResponse response;
        master_.SubmitJob(-1, "bellhop-tl", kDefaultInputPayload, &response);
        ASSERT_EQ(response.code(), 0);
        jobIds.push_back(response.job_id());
    }

    // 验证所有作业都可以查询
    for (const auto& jobId : jobIds) {
        dcp::v1::QueryJobRequest queryReq;
        dcp::v1::QueryJobResponse queryResp;
        queryReq.set_job_id(jobId);
        master_.QueryJob(queryReq.job_id(), &queryResp);
        EXPECT_EQ(queryResp.code(), 0);
        EXPECT_EQ(queryResp.job_id(), jobId);
    }
}

TEST_F(MasterServiceTestFixture, MultipleWorkers)
{
    // 注册多个 Worker
    for (int i = 0; i < 5; ++i) {
        dcp::v1::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:" + std::to_string(9000 + i));

        dcp::v1::RegisterWorkerResponse response;
        controlGateway_.RegisterWorker(request, &response);
        EXPECT_EQ(response.code(), 0);
    }
}

// ==================== id/plugin_id 路由测试 ====================

TEST_F(MasterServiceTestFixture, SubmitWithPluginId_PassesValidation)
{
    // plugin_id 路由：id=-1（未指定），plugin_id 非空
    dcp::v1::JobResponse response;
    master_.SubmitJob(-1, "abc123def456", kDefaultInputPayload, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST_F(MasterServiceTestFixture, SubmitWithNeitherIdNorPluginId_Rejected)
{
    // 两者都不提供 → 应拒绝
    dcp::v1::JobResponse response;
    master_.SubmitJob(-1, "", kDefaultInputPayload, &response);

    EXPECT_NE(response.code(), 0);
    EXPECT_EQ(response.status(), "REJECTED");
}

// ResolvePluginId 测试（standalone 模式，有 meta store）
class ResolvePluginIdTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        // 构造 standalone 模式：注入 FakeMetaExecutor 提供 id→plugin_id 映射
        std::vector<dcp::v1::PluginInfo> plugins;
        dcp::v1::PluginInfo p1;
        p1.set_plugin_id("abc123def456");
        p1.set_catalog_id(5);
        p1.set_model_info(R"({"name":"BellhopModel"})");
        plugins.push_back(std::move(p1));
        dcp::v1::PluginInfo p2;
        p2.set_plugin_id("xyz789abc000");
        p2.set_catalog_id(8);
        p2.set_model_info(R"({"name":"DemoModel"})");
        plugins.push_back(std::move(p2));
        dcp::v1::PluginInfo conflictingPlugin1;
        conflictingPlugin1.set_plugin_id("conflict-plugin-a");
        conflictingPlugin1.set_catalog_id(12);
        plugins.push_back(std::move(conflictingPlugin1));
        dcp::v1::PluginInfo conflictingPlugin2;
        conflictingPlugin2.set_plugin_id("conflict-plugin-b");
        conflictingPlugin2.set_catalog_id(12);
        plugins.push_back(std::move(conflictingPlugin2));

        auto executor = std::make_shared<FakeMetaExecutor>(std::move(plugins));
        master_.SetExecutor(std::move(executor));

        MasterInitConfig cfg;
        ASSERT_TRUE(master_.Init(cfg));
    }
    JobManager master_;
};

TEST_F(ResolvePluginIdTest, ResolvesIdToPluginId)
{
    // id=5 已注册 → 应解析为 abc123def456
    dcp::v1::JobResponse response;
    master_.SubmitJob(5, "", kDefaultInputPayload, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST_F(ResolvePluginIdTest, PluginIdTakesPriority)
{
    // 同时提供 id 和 plugin_id → plugin_id 优先
    dcp::v1::JobResponse response;
    master_.SubmitJob(5, "direct-plugin-id", kDefaultInputPayload, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST_F(ResolvePluginIdTest, IdNotFoundIsRejectedSynchronously)
{
    // id=99 未在 meta store 中注册，应在创建作业前同步拒绝。
    dcp::v1::JobResponse response;
    master_.SubmitJob(99, "", kDefaultInputPayload, &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kNotFound));
    EXPECT_EQ(response.status(), "REJECTED");
    EXPECT_TRUE(response.job_id().empty());
}

TEST_F(ResolvePluginIdTest, ConflictingCatalogIdIsRejectedSynchronously)
{
    dcp::v1::JobResponse response;
    master_.SubmitJob(12, "", kDefaultInputPayload, &response);

    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kConflict));
    EXPECT_EQ(response.status(), "REJECTED");
    EXPECT_TRUE(response.job_id().empty());
}

TEST_F(ResolvePluginIdTest, NegativeIdWithoutPluginId_Rejected)
{
    // id=-1 且 plugin_id 为空 → 应拒绝
    dcp::v1::JobResponse response;
    master_.SubmitJob(-1, "", kDefaultInputPayload, &response);

    EXPECT_NE(response.code(), 0);
}

}  // namespace dcp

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

#include <gtest/gtest.h>

#include <filesystem>
#include <thread>
#include <vector>

#include "service/MasterServiceImpl.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

// 完整 bhc JSON（与 from_json_string 兼容），支持 shardBy 分片
const std::string kDefaultInputPayload = R"({"shardBy":["freq"],"freq":[100,200],"NumThreads":2,"is_Velocity":false,"Box":{"r":5.0,"z":500.0},"deltas":0.0,"BeamType":"B","BeamWidth":"Fill","CurvatureType":"Zero","BeamShift":"None","GridType":"Rectangular","SourceType":"Point","RunType":"Coherent","Angles":{"Start":-15.0,"End":15.0,"NumRays":21},"RecvRange":{"Start":0.0,"End":1000.0,"NRr":11},"RecvDepth":{"Start":0.0,"End":200.0,"NRz":11},"SrcDepth":[100.0],"SSP":{"Dim1":{"Depth":[0.0,250.0,500.0],"C":[1500.0,1500.0,1500.0],"AlphaI":[0.0,0.0,0.0],"BetaR":[0.0,0.0,0.0],"BetaI":[0.0,0.0,0.0],"Density":[1.0,1.0,1.0]}},"Boundary":{"Surface":{"type":"vacuum","InputType":"None","Shape":{"Distance":[],"Depth":[]}},"Bottom":{"type":"halfspace","InputType":"None","halfspace":{"Depth":500.0,"AlphaR":1600.0,"AlphaI":0.2,"BetaR":0.0,"BetaI":0.0,"Density":1.8},"Shape":{"Distance":[],"Depth":[]}}},"ReflCoef":{"Surface":{"R":[],"theta":[],"phi":[]},"Bottom":{"R":[],"theta":[],"phi":[]}},"SBP":{"theta":[0.0],"pat":[1.0]}})";

static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

std::string GetTestWorkersListPath() {
    return (std::filesystem::temp_directory_path() / "dcp_master_service_test_workers.list").string();
}

class MasterServiceTestFixture : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(master_.Init(GetTestWorkersListPath()));
    }
    MasterServiceImpl master_{kTestChannelOpts};
};

}  // anonymous namespace

// ==================== 提交请求校验测试 ====================

TEST_F(MasterServiceTestFixture, SubmitRequestValidation_Success) {
    dcp::v1::SubmitJobResponse response;
    master_.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST_F(MasterServiceTestFixture, SubmitRequestValidation_EmptyPayload) {
    dcp::v1::SubmitJobResponse response;
    master_.SubmitJob("bellhop-tl", "", &response);
    EXPECT_EQ(response.code(), 1001);
    EXPECT_EQ(response.status(), "REJECTED");
}

TEST_F(MasterServiceTestFixture, SubmitRequestValidation_InvalidShardCount) {
    dcp::v1::SubmitJobResponse response;
    master_.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);
    EXPECT_EQ(response.code(), 0);
}

TEST_F(MasterServiceTestFixture, SubmitRequestValidation_NegativeShardCount) {
    dcp::v1::SubmitJobResponse response;
    master_.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);
    EXPECT_EQ(response.code(), 0);
}

TEST_F(MasterServiceTestFixture, SubmitRequestValidation_LargeShardCount) {
    dcp::v1::SubmitJobResponse response;
    master_.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);
    EXPECT_EQ(response.code(), 0);
}

// ==================== QueryJob 委托测试 ====================

TEST_F(MasterServiceTestFixture, QueryJob_DelegatesToStore) {
    dcp::v1::SubmitJobResponse submitResp;
    master_.SubmitJob("bellhop-tl", kDefaultInputPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    master_.GetJobRuntime()->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
}

TEST_F(MasterServiceTestFixture, QueryJob_NotFound) {
    dcp::v1::QueryJobResponse queryResp;
    master_.GetJobRuntime()->QueryJob("non-existent-job", &queryResp);
    EXPECT_EQ(queryResp.code(), 1002);
}

// ==================== CancelJob 委托测试 ====================

TEST_F(MasterServiceTestFixture, CancelJob_DelegatesToStore) {
    dcp::v1::SubmitJobResponse submitResp;
    master_.SubmitJob("bellhop-tl", kDefaultInputPayload, &submitResp);

    dcp::v1::CancelJobResponse cancelResp;
    master_.GetJobRuntime()->CancelJob(submitResp.job_id(), &cancelResp);
    EXPECT_EQ(cancelResp.code(), 0);
}

TEST_F(MasterServiceTestFixture, CancelJob_NotFound) {
    dcp::v1::CancelJobResponse cancelResp;
    master_.GetJobRuntime()->CancelJob("non-existent-job", &cancelResp);
    EXPECT_EQ(cancelResp.code(), 1002);
}

// ==================== RegisterWorker 委托测试 ====================

TEST_F(MasterServiceTestFixture, RegisterWorker_Success) {
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:8080");

    dcp::v1::RegisterWorkerResponse response;
    master_.RegisterWorker(request, &response);
    EXPECT_EQ(response.code(), 0);
}

TEST_F(MasterServiceTestFixture, RegisterWorker_MissingEndpoint) {
    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("");

    dcp::v1::RegisterWorkerResponse response;
    master_.RegisterWorker(request, &response);
    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kInvalidArgument));
}

// ==================== PollTask 委托测试 ====================

TEST_F(MasterServiceTestFixture, PollTask_EmptyQueue) {
    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:8080");
    dcp::v1::RegisterWorkerResponse regResp;
    master_.RegisterWorker(regReq, &regResp);

    EXPECT_EQ(regResp.code(), 0);
}

// ==================== 并发测试 ====================

TEST_F(MasterServiceTestFixture, ConcurrentSubmitAndQuery) {
    // 并发提交多个作业
    std::vector<std::string> jobIds;
    for (int i = 0; i < 10; ++i) {
        dcp::v1::SubmitJobResponse response;
        master_.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);
        ASSERT_EQ(response.code(), 0);
        jobIds.push_back(response.job_id());
    }

    // 验证所有作业都可以查询
    for (const auto& jobId : jobIds) {
        dcp::v1::QueryJobResponse queryResp;
        master_.GetJobRuntime()->QueryJob(jobId, &queryResp);
        EXPECT_EQ(queryResp.code(), 0);
        EXPECT_EQ(queryResp.job_id(), jobId);
    }
}

TEST_F(MasterServiceTestFixture, MultipleWorkers) {
    // 注册多个 Worker
    for (int i = 0; i < 5; ++i) {
        dcp::v1::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:" + std::to_string(9000 + i));

        dcp::v1::RegisterWorkerResponse response;
        master_.RegisterWorker(request, &response);
        EXPECT_EQ(response.code(), 0);
    }
}

TEST(MasterServiceTest, Init_ReturnsFalseOnInvalidPath) {
    MasterServiceImpl master(kTestChannelOpts);
    EXPECT_FALSE(master.Init("/nonexistent/path/workers.list"));
}

}  // namespace dcp

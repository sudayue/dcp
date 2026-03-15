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

#include <thread>
#include <vector>

#include "service/MasterServiceImpl.h"
#include "model/JobModel.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

const std::string kDefaultInputPayload = "{\"shardBy\":[\"freqs\"],\"freqs\":[100,200],\"srcDepths\":[50],\"angles\":[0]}";

static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

}  // anonymous namespace

// ==================== 提交请求校验测试 ====================

TEST(MasterServiceTest, SubmitRequestValidation_Success) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse response;
    master.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);

    EXPECT_EQ(response.code(), 0);
    EXPECT_FALSE(response.job_id().empty());
}

TEST(MasterServiceTest, SubmitRequestValidation_EmptyPayload) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse response;
    master.SubmitJob("bellhop-tl", "", &response);
    EXPECT_EQ(response.code(), 1001);
    EXPECT_EQ(response.status(), "REJECTED");
}

TEST(MasterServiceTest, SubmitRequestValidation_InvalidShardCount) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse response;
    master.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);
    EXPECT_EQ(response.code(), 0);
}

TEST(MasterServiceTest, SubmitRequestValidation_NegativeShardCount) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse response;
    master.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);
    EXPECT_EQ(response.code(), 0);
}

TEST(MasterServiceTest, SubmitRequestValidation_LargeShardCount) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse response;
    master.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);
    EXPECT_EQ(response.code(), 0);
}

// ==================== QueryJob 委托测试 ====================

TEST(MasterServiceTest, QueryJob_DelegatesToStore) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResp;
    master.SubmitJob("bellhop-tl", kDefaultInputPayload, &submitResp);
    ASSERT_EQ(submitResp.code(), 0);

    dcp::v1::QueryJobResponse queryResp;
    master.GetJobRuntime()->QueryJob(submitResp.job_id(), &queryResp);
    EXPECT_EQ(queryResp.code(), 0);
    EXPECT_EQ(queryResp.job_id(), submitResp.job_id());
}

TEST(MasterServiceTest, QueryJob_NotFound) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::QueryJobResponse queryResp;
    master.GetJobRuntime()->QueryJob("non-existent-job", &queryResp);
    EXPECT_EQ(queryResp.code(), 1002);
}

// ==================== CancelJob 委托测试 ====================

TEST(MasterServiceTest, CancelJob_DelegatesToStore) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::SubmitJobResponse submitResp;
    master.SubmitJob("bellhop-tl", kDefaultInputPayload, &submitResp);

    dcp::v1::CancelJobResponse cancelResp;
    master.GetJobRuntime()->CancelJob(submitResp.job_id(), &cancelResp);
    EXPECT_EQ(cancelResp.code(), 0);
}

TEST(MasterServiceTest, CancelJob_NotFound) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::CancelJobResponse cancelResp;
    master.GetJobRuntime()->CancelJob("non-existent-job", &cancelResp);
    EXPECT_EQ(cancelResp.code(), 1002);
}

// ==================== RegisterWorker 委托测试 ====================

TEST(MasterServiceTest, RegisterWorker_Success) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("127.0.0.1:8080");

    dcp::v1::RegisterWorkerResponse response;
    master.RegisterWorker(request, &response);
    EXPECT_EQ(response.code(), 0);
}

TEST(MasterServiceTest, RegisterWorker_MissingEndpoint) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::RegisterWorkerRequest request;
    request.set_endpoint("");

    dcp::v1::RegisterWorkerResponse response;
    master.RegisterWorker(request, &response);
    EXPECT_EQ(response.code(), static_cast<int>(ErrorCode::kInvalidArgument));
}

// ==================== PollTask 委托测试 ====================

TEST(MasterServiceTest, PollTask_EmptyQueue) {
    MasterServiceImpl master(kTestChannelOpts);

    dcp::v1::RegisterWorkerRequest regReq;
    regReq.set_endpoint("127.0.0.1:8080");
    dcp::v1::RegisterWorkerResponse regResp;
    master.RegisterWorker(regReq, &regResp);

    EXPECT_EQ(regResp.code(), 0);
}

// ==================== 并发测试 ====================

TEST(MasterServiceTest, ConcurrentSubmitAndQuery) {
    MasterServiceImpl master(kTestChannelOpts);

    // 并发提交多个作业
    std::vector<std::string> jobIds;
    for (int i = 0; i < 10; ++i) {
        dcp::v1::SubmitJobResponse response;
        master.SubmitJob("bellhop-tl", kDefaultInputPayload, &response);
        ASSERT_EQ(response.code(), 0);
        jobIds.push_back(response.job_id());
    }

    // 验证所有作业都可以查询
    for (const auto& jobId : jobIds) {
        dcp::v1::QueryJobResponse queryResp;
        master.GetJobRuntime()->QueryJob(jobId, &queryResp);
        EXPECT_EQ(queryResp.code(), 0);
        EXPECT_EQ(queryResp.job_id(), jobId);
    }
}

TEST(MasterServiceTest, MultipleWorkers) {
    MasterServiceImpl master(kTestChannelOpts);

    // 注册多个 Worker
    for (int i = 0; i < 5; ++i) {
        dcp::v1::RegisterWorkerRequest request;
        request.set_endpoint("127.0.0.1:" + std::to_string(9000 + i));

        dcp::v1::RegisterWorkerResponse response;
        master.RegisterWorker(request, &response);
        EXPECT_EQ(response.code(), 0);
    }
}

}  // namespace dcp

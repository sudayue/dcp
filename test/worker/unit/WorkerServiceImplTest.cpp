#include <gtest/gtest.h>

#include <string>
#include <vector>

#include "PluginManager/PluginRuntime.h"
#include "Service/WorkerExecutionServiceImpl.h"
#include "Service/WorkerServiceImpl.h"
#include "WorkerComponent.h"
#include "plugins/PluginConstants.h"

namespace dcp {
namespace {

class FakePluginRuntime final : public PluginRuntime
{
public:
    void StopAll() override {}

    std::vector<std::string> ListAlgorithms() const override { return {"test-runtime"}; }

    /// 最后收到的请求（用于测试验证透传字段）
    dcp::plugin::v1::PluginExecuteRequest lastRequest;

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* pluginReq,
                 dcp::plugin::v1::PluginExecuteResponse* pluginResp) override
    {
        lastRequest.CopyFrom(*pluginReq);

        if (pluginReq->algorithm() != "test-runtime") {
            pluginResp->set_code(404);
            pluginResp->set_message("unknown algorithm");
            return false;
        }

        const std::string& mode = pluginReq->payload_json();

        if (mode == R"({"mode":"transport_error"})") {
            pluginResp->set_code(7001);
            pluginResp->set_message("plugin runtime unavailable");
            return false;
        }
        if (mode == R"({"mode":"business_error"})") {
            pluginResp->set_code(5001);
            pluginResp->set_message("business error");
            return true;
        }

        // 默认返回结果
        dcp::plugin::v1::AlgorithmResult algoResult;
        (*algoResult.mutable_result()->mutable_fields())["message"].set_string_value("hello runtime");
        pluginResp->mutable_result()->CopyFrom(algoResult);

        pluginResp->set_code(0);
        pluginResp->set_message("ok");
        return true;
    }
};

// 将 WorkerComponent::Execute 委托给注入的 PluginRuntime，绕过 brpc 路由，
// 聚焦测试 WorkerServiceImpl::ExecuteJob 对 Execute 返回值的处理。
class TestWorkerComponent : public WorkerComponent
{
public:
    explicit TestWorkerComponent(PluginRuntime* runtime) : m_testRuntime(runtime) {}

    bool Execute(const dcp::plugin::v1::PluginExecuteRequest* request,
                 dcp::plugin::v1::PluginExecuteResponse* response) override
    {
        return m_testRuntime->Execute(request, response);
    }

private:
    PluginRuntime* m_testRuntime;
};

}  // namespace

TEST(WorkerServiceImplTest, ResultIsReturnedToCaller)
{
    FakePluginRuntime runtime;
    TestWorkerComponent component(&runtime);
    WorkerServiceImpl service(&component);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-text");
    request.set_algorithm("test-runtime");
    request.set_payload_json(R"({"mode":"text"})");
    request.set_id(0);

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 0);
    EXPECT_EQ(response.message(), "ok");
    ASSERT_TRUE(response.has_result());
    EXPECT_EQ(response.result().result().fields().at("message").string_value(), "hello runtime");
}

TEST(WorkerServiceImplTest, BusinessErrorBecomesWorkerFailure)
{
    FakePluginRuntime runtime;
    TestWorkerComponent component(&runtime);
    WorkerServiceImpl service(&component);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-error");
    request.set_algorithm("test-runtime");
    request.set_payload_json(R"({"mode":"business_error"})");
    request.set_id(0);

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 5001);
    EXPECT_EQ(response.message(), "business error");
}

TEST(WorkerServiceImplTest, TransportErrorBecomesWorkerFailure)
{
    FakePluginRuntime runtime;
    TestWorkerComponent component(&runtime);
    WorkerServiceImpl service(&component);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-transport");
    request.set_algorithm("test-runtime");
    request.set_payload_json(R"({"mode":"transport_error"})");
    request.set_id(0);

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), 7001);
    EXPECT_EQ(response.message(), "plugin runtime unavailable");
}

TEST(WorkerServiceImplTest, PluginIdIsPassedThroughToPluginRuntime)
{
    FakePluginRuntime runtime;
    TestWorkerComponent component(&runtime);
    WorkerServiceImpl service(&component);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-plugin-id");
    request.set_algorithm("test-runtime");
    request.set_plugin_id("abc123def456");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    // 验证 plugin_id 被正确透传到 PluginExecuteRequest
    EXPECT_EQ(runtime.lastRequest.route_target_case(), dcp::plugin::v1::PluginExecuteRequest::kPluginId);
    EXPECT_EQ(runtime.lastRequest.plugin_id(), "abc123def456");
    EXPECT_EQ(runtime.lastRequest.algorithm(), "test-runtime");
    EXPECT_EQ(response.code(), 0);
}

TEST(WorkerServiceImplTest, CatalogIdIsPassedThroughToPluginRuntime)
{
    FakePluginRuntime runtime;
    TestWorkerComponent component(&runtime);
    WorkerServiceImpl service(&component);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-catalog-id");
    request.set_algorithm("test-runtime");
    request.set_id(0);

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(runtime.lastRequest.route_target_case(), dcp::plugin::v1::PluginExecuteRequest::kId);
    EXPECT_EQ(runtime.lastRequest.id(), 0);
    EXPECT_EQ(response.code(), 0);
}

TEST(WorkerServiceImplTest, MissingRouteTargetIsRejected)
{
    FakePluginRuntime runtime;
    TestWorkerComponent component(&runtime);
    WorkerServiceImpl service(&component);

    dcp::v1::ExecuteJobRequest request;
    request.set_job_id("job-without-route");
    request.set_algorithm("test-runtime");

    dcp::v1::ExecuteJobResponse response;
    service.ExecuteJob(nullptr, &request, &response, nullptr);

    EXPECT_EQ(response.code(), kPluginErrorMissingParam);
    EXPECT_EQ(response.message(), "缺少插件路由目标");
    EXPECT_EQ(runtime.lastRequest.route_target_case(), dcp::plugin::v1::PluginExecuteRequest::ROUTE_TARGET_NOT_SET);
}

TEST(WorkerExecutionServiceImplTest, PublicRpcReturnsStructuredNotFoundStatus)
{
    WorkerComponent component;
    WorkerExecutionServiceImpl service(&component);
    dcp::v1::StartTaskRequest startRequest;
    startRequest.set_job_id("job-no-route");
    startRequest.set_route_key("model/7");
    startRequest.set_payload_json("{}");
    dcp::v1::StartTaskResponse startResponse;
    service.StartTask(nullptr, &startRequest, &startResponse, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, startResponse.status().code());

    dcp::v1::GetTaskRequest getRequest;
    getRequest.set_job_id("missing-job");
    dcp::v1::GetTaskResponse getResponse;
    service.GetTask(nullptr, &getRequest, &getResponse, nullptr);
    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, getResponse.status().code());
}

TEST(WorkerExecutionServiceImplTest, CalculateTaskWithoutRouteReturnsStructuredNotFound)
{
    WorkerComponent component;
    WorkerExecutionServiceImpl service(&component);
    dcp::v1::CalculateTaskRequest request;
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::CalculateTaskResponse response;

    service.CalculateTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
}

}  // namespace dcp

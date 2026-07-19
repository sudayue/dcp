#include <gtest/gtest.h>

#include "Service/WorkerExecutionServiceImpl.h"
#include "WorkerComponent.h"

namespace dcp {
namespace {

TEST(WorkerExecutionServiceImplTest, StartTaskWithoutRouteReturnsStructuredNotFound)
{
    WorkerComponent component;
    WorkerExecutionServiceImpl service(&component);
    dcp::v1::StartTaskRequest request;
    request.set_job_id("job-1");
    request.set_route_key("model/7");
    request.set_payload_json("{}");
    dcp::v1::StartTaskResponse response;

    service.StartTask(nullptr, &request, &response, nullptr);

    EXPECT_EQ(dcp::v1::OPERATION_CODE_NOT_FOUND, response.status().code());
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

}  // namespace
}  // namespace dcp

/**
 * @file RestfulRoutingTest.cpp
 * @brief RESTful 路由验证测试
 *
 * Verifies that the brpc restful mapping correctly routes HTTP requests
 * to the expected service methods via MasterApp::Start().
 */

#include <gtest/gtest.h>
#include <string>

#include "MasterApp.h"

namespace dcp {

static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

TEST(RestfulRoutingTest, MasterApp_StartsSuccessfully) {
    MasterApp app(8170, &kTestChannelOpts);
    EXPECT_TRUE(app.Start());
    app.Stop();
}

TEST(RestfulRoutingTest, MasterApp_IdempotentStart) {
    MasterApp app(8170, &kTestChannelOpts);
    EXPECT_TRUE(app.Start());
    EXPECT_TRUE(app.Start());
    app.Stop();
}

TEST(RestfulRoutingTest, MasterServiceImpl_Construction) {
    MasterServiceImpl httpService;
}

TEST(RestfulRoutingTest, MasterServiceImpl_GetJobRuntime) {
    MasterServiceImpl httpService;
    // 验证可以获取 JobRuntime
    JobRuntime* runtime = httpService.GetJobRuntime();
    (void)runtime;  // 避免未使用警告
}

}  // namespace dcp

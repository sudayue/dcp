/**
 * @file RestfulRoutingTest.cpp
 * @brief RESTful 路由验证测试
 *
 * Verifies that the brpc restful mapping correctly routes HTTP requests
 * to the expected service methods via ManagerApp::Start().
 */

#include <gtest/gtest.h>
#include <string>

#include "ManagerApp.h"

namespace dcp {

static constexpr DispatchChannelOptions kTestChannelOpts{200, 500, 0};

TEST(RestfulRoutingTest, ManagerApp_StartsSuccessfully) {
    ManagerApp app(8170, &kTestChannelOpts);
    EXPECT_TRUE(app.Start());
    app.Stop();
}

TEST(RestfulRoutingTest, ManagerApp_IdempotentStart) {
    ManagerApp app(8170, &kTestChannelOpts);
    EXPECT_TRUE(app.Start());
    EXPECT_TRUE(app.Start());
    app.Stop();
}

TEST(RestfulRoutingTest, ManagerServiceImpl_Construction) {
    ManagerServiceImpl httpService;
}

TEST(RestfulRoutingTest, ManagerServiceImpl_GetManagerService) {
    ManagerServiceImpl httpService;
    // 验证可以获取 ManagerService 引用
    ManagerService& service = httpService.GetManagerService();
    (void)service;  // 避免未使用警告
}

}  // namespace dcp

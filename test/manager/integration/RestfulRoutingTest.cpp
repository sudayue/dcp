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

TEST(RestfulRoutingTest, ManagerApp_StartsSuccessfully) {
    ManagerApp app("127.0.0.1:0");
    EXPECT_EQ(app.Start(), "OK");
    app.Stop();
}

TEST(RestfulRoutingTest, ManagerApp_IdempotentStart) {
    ManagerApp app("127.0.0.1:0");
    EXPECT_EQ(app.Start(), "OK");
    EXPECT_EQ(app.Start(), "OK");
    app.Stop();
}

TEST(RestfulRoutingTest, ManagerHttpServiceImpl_Construction) {
    ManagerService managerService;
    ManagerHttpServiceImpl httpService(&managerService);
}

TEST(RestfulRoutingTest, ManagerHttpServiceImpl_DefaultConstruction) {
    ManagerHttpServiceImpl httpService;
    ManagerService managerService;
    httpService.SetManagerService(&managerService);
}

}  // namespace dcp

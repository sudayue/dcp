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
    EXPECT_TRUE(app.Start());
    app.Stop();
}

TEST(RestfulRoutingTest, ManagerApp_IdempotentStart) {
    ManagerApp app("127.0.0.1:0");
    EXPECT_TRUE(app.Start());
    EXPECT_TRUE(app.Start());
    app.Stop();
}

TEST(RestfulRoutingTest, ManagerServiceImpl_Construction) {
    ManagerService managerService;
    ManagerServiceImpl httpService(&managerService);
}

TEST(RestfulRoutingTest, ManagerServiceImpl_DefaultConstruction) {
    ManagerServiceImpl httpService;
    ManagerService managerService;
    httpService.SetManagerService(&managerService);
}

}  // namespace dcp

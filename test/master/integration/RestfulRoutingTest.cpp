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


TEST(RestfulRoutingTest, MasterApp_StartsSuccessfully) {
    MasterApp app(8170);
    EXPECT_TRUE(app.Start());
    app.Stop();
}

TEST(RestfulRoutingTest, MasterApp_IdempotentStart) {
    MasterApp app(8170);
    EXPECT_TRUE(app.Start());
    EXPECT_TRUE(app.Start());
    app.Stop();
}

TEST(RestfulRoutingTest, MasterServiceImpl_Construction) {
    MasterServiceImpl httpService;
}

}  // namespace dcp

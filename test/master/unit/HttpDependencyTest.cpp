/**
 * @file HttpDependencyTest.cpp
 * @brief cpp-httplib Conan/CMake 编译合同测试
 */

#include <gtest/gtest.h>
#include <httplib.h>

TEST(HttpDependencyTest, ConanTargetProvidesServerApi)
{
    httplib::Server server;

    EXPECT_TRUE(server.is_valid());
}

/** @brief 原生 brpc HTTP 测试客户端区分 HTTP 响应和传输失败。 */

#include <brpc/server.h>
#include <gtest/gtest.h>

#include "HttpClient.h"

TEST(HttpDependencyTest, NativeHttpPreservesErrorResponsesAndSeparatesTransportFailure)
{
    brpc::Server server;
    ASSERT_EQ(server.Start("127.0.0.1:0", nullptr), 0);
    const auto port = server.listen_address().port;
    dcp::test::HttpClient client("127.0.0.1", port);
    const auto healthy = client.Request(brpc::HTTP_METHOD_GET, "/health");
    if (!healthy.response) {
        FAIL() << "未收到完整 HTTP 响应：" << healthy.transportError;
    }
    EXPECT_EQ(healthy.transportErrorCode, 0);
    EXPECT_EQ(healthy.response->statusCode, 200);

    const auto absent = client.Request(brpc::HTTP_METHOD_GET, "/missing-http-test-method");
    if (!absent.response) {
        FAIL() << "未收到完整 HTTP 响应：" << absent.transportError;
    }
    EXPECT_EQ(absent.transportErrorCode, 0);
    EXPECT_EQ(absent.response->statusCode, 404);
    EXPECT_FALSE(absent.response->body.empty());
    EXPECT_FALSE(absent.response->HeaderValue("content-type").empty());

    ASSERT_EQ(server.Stop(0), 0);
    ASSERT_EQ(server.Join(), 0);
    const auto unavailable = client.Request(brpc::HTTP_METHOD_GET, "/health");
    EXPECT_FALSE(unavailable.response);
    EXPECT_NE(unavailable.transportErrorCode, 0);
    EXPECT_FALSE(unavailable.transportError.empty());
}

/**
 * @file EndpointTest.cpp
 * @brief 固定 endpoint 解析与策略校验测试
 */

#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "infra/net/Endpoint.h"

namespace dcp::net {
namespace {

TEST(EndpointTest, ParsesFixedEndpoint)
{
    const Endpoint endpoint = RequireFixed("worker.endpoint", "127.0.0.1:8720");
    EXPECT_EQ("127.0.0.1", endpoint.host);
    EXPECT_EQ(8720U, endpoint.port);
}

TEST(EndpointTest, RejectsDynamicAndWildcardEndpoint)
{
    EXPECT_THROW(RequireFixed("worker.endpoint", "127.0.0.1:0"), std::runtime_error);
    EXPECT_THROW(RequireFixed("worker.endpoint", "0.0.0.0:8720"), std::runtime_error);
}

TEST(EndpointTest, SupportsExplicitListenWildcard)
{
    const Endpoint endpoint = RequireFixed("plugin.listen_endpoint", "0.0.0.0:8721", true);
    EXPECT_TRUE(IsWildcard(endpoint.host));
    EXPECT_EQ(8721U, endpoint.port);
}

TEST(EndpointTest, EnforcesLoopbackWhenRequested)
{
    EXPECT_NO_THROW(RequireFixed("standalone.worker_endpoint", "localhost:8720", false, true));
    EXPECT_THROW(RequireFixed("standalone.worker_endpoint", "192.0.2.10:8720", false, true), std::runtime_error);
}

TEST(EndpointTest, RejectsEmbeddedNulBeforePassingEndpointsToCInterfaces)
{
    using namespace std::string_literals;
    for (const auto& endpoint : {"127.0.0.1:9000\0ignored:8720"s, "worker\0.example:8720"s, "127.0.0.1:8720\0"s}) {
        SCOPED_TRACE(endpoint);
        EXPECT_THROW(RequireFixed("worker.endpoint", endpoint), std::runtime_error);
    }
    for (const auto& endpoint :
         {"192.0.2.10\0ignored:8720"s, "[::1\0ignored]:8720"s, "worker\0.example:8720"s, "192.0.2.10:8720\0"s}) {
        SCOPED_TRACE(endpoint);
        EXPECT_FALSE(IsValidAdvertisedEndpoint(endpoint));
    }
}

TEST(EndpointTest, AdvertisedDnsLabelsRejectEdgeHyphensAndPreserveValidHosts)
{
    for (const auto* endpoint :
         {"-worker.example:9200", "worker-.example:9200", "worker.-example:9200", "worker.example-:9200",
          "-.example:9200"}) {
        SCOPED_TRACE(endpoint);
        EXPECT_FALSE(IsValidAdvertisedEndpoint(endpoint));
    }
    for (const auto* endpoint :
         {"w:1", "worker-1.example:65535", "Worker.EXAMPLE:9200", "127.0.0.1:9200", "[::1]:9200"}) {
        SCOPED_TRACE(endpoint);
        EXPECT_TRUE(IsValidAdvertisedEndpoint(endpoint));
    }
}

TEST(EndpointTest, AdvertisedPortsConsumeEveryDigitAndKeepBracketRules)
{
    for (const auto* endpoint :
         {"host.example:", "host.example:0", "host.example:65536", "host.example:80tail", "host.example:+80",
          "host.example: 80", "[::1]80", "[::1]:80tail"}) {
        SCOPED_TRACE(endpoint);
        EXPECT_FALSE(IsValidAdvertisedEndpoint(endpoint));
    }
    EXPECT_TRUE(IsValidAdvertisedEndpoint("host.example:1"));
    EXPECT_TRUE(IsValidAdvertisedEndpoint("[::1]:65535"));
}

TEST(EndpointTest, CidrPrefixesConsumeEveryDigitIncludingZeroAndFullWidth)
{
    EXPECT_TRUE(IsAdvertisedEndpointAllowed("192.0.2.4:80", {"0.0.0.0/0"}));
    EXPECT_TRUE(IsAdvertisedEndpointAllowed("192.0.2.4:80", {"192.0.2.4/32"}));
    EXPECT_FALSE(IsAdvertisedEndpointAllowed("192.0.2.5:80", {"192.0.2.4/32"}));
    for (const auto* rule : {"192.0.2.0/", "192.0.2.0/33", "192.0.2.0/-1", "192.0.2.0/24tail"}) {
        SCOPED_TRACE(rule);
        EXPECT_FALSE(IsAdvertisedEndpointAllowed("192.0.2.4:80", {rule}));
    }
}
}  // namespace
}  // namespace dcp::net

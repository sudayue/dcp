/**
 * @file PluginRegistrationValidatorTest.cpp
 * @brief Plugin 注册静态 endpoint 校验测试
 */

#include <gtest/gtest.h>

#include "Plugin/Registration/PluginRegistrationValidator.h"

namespace dcp {
namespace {

TEST(PluginRegistrationValidatorTest, ExtractsPortOnlyFromValidAdvertisedEndpoint)
{
    EXPECT_EQ(9001, ExtractValidPluginEndpointPort("127.0.0.1:9001"));
    EXPECT_EQ(9002, ExtractValidPluginEndpointPort("[::1]:9002"));
    EXPECT_EQ(9003, ExtractValidPluginEndpointPort("plugin.example:9003"));
    EXPECT_FALSE(ExtractValidPluginEndpointPort("127.0.0.1").has_value());
    EXPECT_FALSE(ExtractValidPluginEndpointPort("127.0.0.1:0").has_value());
    EXPECT_FALSE(ExtractValidPluginEndpointPort("127.0.0.1:65536").has_value());
}

TEST(PluginRegistrationValidatorTest, RejectsWildcardAdvertisedEndpoint)
{
    EXPECT_FALSE(ExtractValidPluginEndpointPort("0.0.0.0:9001").has_value());
    EXPECT_FALSE(ExtractValidPluginEndpointPort("[::]:9001").has_value());
    EXPECT_FALSE(ExtractValidPluginEndpointPort("[0:0:0:0:0:0:0:0]:9001").has_value());
}

TEST(PluginRegistrationValidatorTest, RejectsMalformedAdvertisedHost)
{
    EXPECT_FALSE(ExtractValidPluginEndpointPort("::1:9001").has_value());
    EXPECT_FALSE(ExtractValidPluginEndpointPort("host:name:9001").has_value());
    EXPECT_FALSE(ExtractValidPluginEndpointPort("bad host:9001").has_value());
    EXPECT_FALSE(ExtractValidPluginEndpointPort("999.999.999.999:9001").has_value());
    EXPECT_FALSE(ExtractValidPluginEndpointPort("-bad.example:9001").has_value());
}

}  // namespace
}  // namespace dcp

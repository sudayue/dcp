/**
 * @file PluginDescriptorTest.cpp
 * @brief 共享 Plugin 描述协议测试
 */

#include <optional>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "Protocol/PluginDescriptorValidation.h"
#include "plugin_descriptor.pb.h"

namespace dcp {
namespace {

TEST(PluginDescriptorTest, ModelAndHostDetailsAreMutuallyExclusive)
{
    dcp::v1::PluginDescriptor descriptor;
    descriptor.set_plugin_id(7);
    descriptor.set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor.mutable_model()->set_algorithm("PROPOGATION_TL");

    EXPECT_TRUE(descriptor.has_model());
    EXPECT_FALSE(descriptor.has_host());

    descriptor.set_type(dcp::v1::PLUGIN_TYPE_HOST);
    descriptor.mutable_host()->add_capabilities("calculate");

    EXPECT_FALSE(descriptor.has_model());
    EXPECT_TRUE(descriptor.has_host());
}

TEST(PluginDescriptorTest, StableEnumValuesMatchArchitectureContract)
{
    EXPECT_EQ(0, dcp::v1::PLUGIN_TYPE_UNSPECIFIED);
    EXPECT_EQ(1, dcp::v1::PLUGIN_TYPE_MODEL);
    EXPECT_EQ(2, dcp::v1::PLUGIN_TYPE_HOST);
}

TEST(PluginDescriptorTest, ValidatesDetailAndBuildsCanonicalRoute)
{
    dcp::v1::PluginDescriptor model;
    model.set_plugin_id(7);
    model.set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    model.mutable_model()->set_algorithm("predict");
    EXPECT_TRUE(IsValidPluginDescriptor(model));
    EXPECT_EQ(std::optional<std::string>("model/7"), BuildPluginRouteKey(model));
    EXPECT_EQ(std::vector<std::string>({"predict"}), ListPluginCapabilities(model));

    dcp::v1::PluginDescriptor host;
    host.set_plugin_id(1001);
    host.set_type(dcp::v1::PLUGIN_TYPE_HOST);
    host.mutable_host()->add_capabilities("calculate");
    EXPECT_TRUE(IsValidPluginDescriptor(host));
    EXPECT_EQ(std::optional<std::string>("host/1001"), BuildPluginRouteKey(host));
}

TEST(PluginDescriptorTest, RejectsMissingOrMismatchedDetail)
{
    dcp::v1::PluginDescriptor descriptor;
    descriptor.set_plugin_id(7);
    descriptor.set_type(dcp::v1::PLUGIN_TYPE_MODEL);
    descriptor.mutable_host()->add_capabilities("calculate");
    EXPECT_FALSE(IsValidPluginDescriptor(descriptor));

    descriptor.mutable_model()->set_algorithm("");
    EXPECT_FALSE(IsValidPluginDescriptor(descriptor));

    descriptor.set_plugin_id(0);
    descriptor.mutable_model()->set_algorithm("predict");
    EXPECT_FALSE(IsValidPluginDescriptor(descriptor));
}

}  // namespace
}  // namespace dcp

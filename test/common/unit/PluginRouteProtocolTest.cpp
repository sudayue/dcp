/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

#include <cstdint>
#include <string>

#include <google/protobuf/io/coded_stream.h>
#include <google/protobuf/io/zero_copy_stream_impl_lite.h>
#include <gtest/gtest.h>

#include "plugin_runtime.pb.h"
#include "scheduler.pb.h"

namespace dcp {
namespace {

/**
 * @brief 按旧版独立字段布局编码插件执行请求的路由字段
 * @return 包含旧版 id=5 和 plugin_id=6 的 protobuf 线数据
 */
std::string EncodeLegacyPluginRoute(int id, const std::string& pluginId)
{
    std::string wireData;
    google::protobuf::io::StringOutputStream stringStream(&wireData);
    google::protobuf::io::CodedOutputStream codedStream(&stringStream);
    codedStream.WriteTag((5U << 3U) | 0U);
    codedStream.WriteVarint64(static_cast<std::uint64_t>(static_cast<std::int64_t>(id)));
    codedStream.WriteTag((6U << 3U) | 2U);
    codedStream.WriteVarint32(static_cast<std::uint32_t>(pluginId.size()));
    codedStream.WriteRaw(pluginId.data(), static_cast<int>(pluginId.size()));
    return wireData;
}

TEST(PluginRouteProtocolTest, LegacyPluginRequestSelectsLastRouteField)
{
    dcp::plugin::v1::PluginExecuteRequest request;
    ASSERT_TRUE(request.ParseFromString(EncodeLegacyPluginRoute(-1, "legacy-plugin")));

    EXPECT_EQ(request.route_target_case(), dcp::plugin::v1::PluginExecuteRequest::kPluginId);
    EXPECT_EQ(request.plugin_id(), "legacy-plugin");
}

TEST(PluginRouteProtocolTest, SettingSecondRouteTargetClearsFirst)
{
    dcp::v1::ExecuteJobRequest request;
    request.set_id(7);
    request.set_plugin_id("selected-plugin");

    EXPECT_EQ(request.route_target_case(), dcp::v1::ExecuteJobRequest::kPluginId);
    EXPECT_EQ(request.id(), 0);
    EXPECT_EQ(request.plugin_id(), "selected-plugin");
}

TEST(PluginRouteProtocolTest, JobRequestDistinguishesMissingRouteFromCatalogZero)
{
    dcp::v1::JobRequest request;
    EXPECT_EQ(request.route_target_case(), dcp::v1::JobRequest::ROUTE_TARGET_NOT_SET);

    request.set_id(0);
    EXPECT_EQ(request.route_target_case(), dcp::v1::JobRequest::kId);
    EXPECT_EQ(request.id(), 0);
}

TEST(PluginRouteProtocolTest, ExistingRouteFieldNumbersRemainStable)
{
    const auto* pluginDescriptor = dcp::plugin::v1::PluginExecuteRequest::descriptor();
    const auto* workerDescriptor = dcp::v1::ExecuteJobRequest::descriptor();
    const auto* jobDescriptor = dcp::v1::JobRequest::descriptor();

    ASSERT_NE(pluginDescriptor->FindFieldByName("id"), nullptr);
    ASSERT_NE(pluginDescriptor->FindFieldByName("plugin_id"), nullptr);
    ASSERT_NE(workerDescriptor->FindFieldByName("plugin_id"), nullptr);
    ASSERT_NE(jobDescriptor->FindFieldByName("id"), nullptr);
    ASSERT_NE(jobDescriptor->FindFieldByName("plugin_id"), nullptr);
    EXPECT_EQ(pluginDescriptor->FindFieldByName("id")->number(), 5);
    EXPECT_EQ(pluginDescriptor->FindFieldByName("plugin_id")->number(), 6);
    EXPECT_EQ(workerDescriptor->FindFieldByName("plugin_id")->number(), 5);
    EXPECT_EQ(jobDescriptor->FindFieldByName("id")->number(), 2);
    EXPECT_EQ(jobDescriptor->FindFieldByName("plugin_id")->number(), 3);
}

}  // namespace
}  // namespace dcp

/** @brief 插件目录的显式时间、身份及替换合同 */
#include <chrono>

#include <gtest/gtest.h>

#include "Plugin/PluginCatalog.h"

namespace dcp {
namespace {
TEST(PluginCatalogTest, DifferentKeyCannotClaimLiveEndpoint)
{
    const auto now = worker::TimePoint{};
    PluginCatalog catalog({std::chrono::milliseconds(10)});
    worker::RegisterPluginCommand original{{{PluginType::kModel, "", 7}, "模型"}, "one", "localhost:9000"};
    ASSERT_TRUE(catalog.ReplaceVerified(original, now).IsSuccess());
    auto conflicting = original;
    conflicting.instanceId = "two";
    conflicting.identity.key.id = 8;
    EXPECT_EQ(RegisterStatus::kConflict, catalog.ReplaceVerified(conflicting, now).status);
    EXPECT_TRUE(catalog.ReplaceVerified(conflicting, now + std::chrono::milliseconds(10)).IsSuccess());
    EXPECT_EQ(1U, catalog.Count(now + std::chrono::milliseconds(10)));
    EXPECT_EQ(1U, catalog.Expire(now + std::chrono::milliseconds(10)).size());
    EXPECT_TRUE(catalog.Find("two", now + std::chrono::milliseconds(10)));
}

TEST(PluginCatalogTest, IdentityReplacementAndExpiry)
{
    const auto now = worker::TimePoint{};
    PluginCatalog catalog({std::chrono::milliseconds(10)});
    worker::RegisterPluginCommand command;
    command.identity = {{PluginType::kModel, "", 7}, "模型"};
    command.instanceId = "old";
    command.rpcEndpoint = "localhost:9000";
    ASSERT_TRUE(catalog.ReplaceVerified(command, now).IsChanged());
    EXPECT_EQ(RegisterStatus::kIdempotent, catalog.ReplaceVerified(command, now).status);
    command.identity.name = "冲突";
    EXPECT_EQ(RegisterStatus::kConflict, catalog.ReplaceVerified(command, now).status);
    command.identity.name = "模型";
    command.instanceId = "new";
    const auto replaced = catalog.ReplaceVerified(command, now);
    ASSERT_TRUE(replaced.replaced.has_value());
    EXPECT_EQ("old", replaced.replaced->instance.instanceId);
    EXPECT_FALSE(catalog.Touch({command.rpcEndpoint, "old"}, now));
    EXPECT_FALSE(catalog.Remove({command.rpcEndpoint, "old"}, worker::PluginRemovalReason::kRuntimeReplaced));
    const auto route = execution_contract::RouteKey::FromPluginKey(command.identity.key);
    EXPECT_TRUE(catalog.Select(route, now + std::chrono::milliseconds(9)));
    EXPECT_FALSE(catalog.Select(route, now + std::chrono::milliseconds(10)));
    EXPECT_FALSE(catalog.Touch({command.rpcEndpoint, "new"}, now + std::chrono::milliseconds(10)));
    EXPECT_EQ(1U, catalog.Expire(now + std::chrono::milliseconds(10)).size());
    EXPECT_TRUE(catalog.Expire(now + std::chrono::milliseconds(10)).empty());
}
}  // namespace
}  // namespace dcp

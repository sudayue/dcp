/*
DCP 分布式计算平台
基于 brpc 和 protobuf 构建

本程序为自由软件，遵循 GPL-3.0 许可证
*/

#include <chrono>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "PluginManager/PluginRegistry.h"

namespace dcp {
namespace {

PluginRegistrationClaim MakeClaim(std::string pluginId, std::string instanceId, int port, int catalogId,
                                  std::vector<std::string> functions)
{
    PluginRegistrationClaim claim;
    claim.pluginId = std::move(pluginId);
    claim.instanceId = std::move(instanceId);
    claim.advertisedEndpoint = "127.0.0.1:" + std::to_string(port);
    claim.pluginVersion = "1.0.0";
    claim.pluginType = "model";
    claim.metadataDigest = "digest-" + claim.instanceId;
    claim.port = port;
    claim.catalogId = catalogId;
    claim.functions = std::move(functions);
    return claim;
}

TEST(PluginRegistryTest, RegisterNewPluginCreatesInstanceIdentity)
{
    PluginRegistry registry;
    const PluginRegistrationResult registration =
        registry.Register(MakeClaim("pid-a", "instance-a", 9001, -1, {"func-a"}));

    ASSERT_TRUE(registration.IsSuccess());
    EXPECT_TRUE(registration.IsChanged());
    EXPECT_GT(registration.route.generation, 0U);
    EXPECT_FALSE(registration.route.leaseToken.empty());
    EXPECT_EQ(registry.Count(), 1U);
}

TEST(PluginRegistryTest, ExactRegistrationIsIdempotent)
{
    PluginRegistry registry;
    const PluginRegistrationClaim claim = MakeClaim("pid-a", "instance-a", 9001, -1, {"func-a"});
    const PluginRegistrationResult firstRegistration = registry.Register(claim);
    const PluginRegistrationResult secondRegistration = registry.Register(claim);

    ASSERT_TRUE(firstRegistration.IsSuccess());
    ASSERT_TRUE(secondRegistration.IsSuccess());
    EXPECT_FALSE(secondRegistration.IsChanged());
    EXPECT_EQ(secondRegistration.route.generation, firstRegistration.route.generation);
    EXPECT_EQ(secondRegistration.route.leaseToken, firstRegistration.route.leaseToken);
}

TEST(PluginRegistryTest, SameEndpointWithDifferentInstanceCreatesNewGeneration)
{
    PluginRegistry registry;
    const PluginRegistrationResult firstRegistration =
        registry.Register(MakeClaim("pid-a", "instance-old", 9001, -1, {"func-a"}));
    PluginRegistrationClaim replacementClaim = MakeClaim("pid-a", "instance-new", 9001, -1, {"func-a"});
    const PluginRegistrationResult replacementRegistration = registry.Register(replacementClaim);

    ASSERT_TRUE(replacementRegistration.IsSuccess());
    EXPECT_GT(replacementRegistration.route.generation, firstRegistration.route.generation);
    EXPECT_NE(replacementRegistration.route.leaseToken, firstRegistration.route.leaseToken);
    EXPECT_EQ(registry.FindRoute("pid-a")->instanceId, "instance-new");
}

TEST(PluginRegistryTest, ReplacementAtomicallyRefreshesFunctionAndCatalogIndexes)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("pid-a", "instance-old", 9001, 5, {"func-a", "func-old"})).IsSuccess());
    ASSERT_TRUE(registry.Register(MakeClaim("pid-a", "instance-new", 9002, 8, {"func-a", "func-new"})).IsSuccess());

    EXPECT_FALSE(registry.FindPluginByFunction("func-old").has_value());
    EXPECT_EQ(registry.FindPluginByFunction("func-new"), std::optional<std::string>("pid-a"));
    EXPECT_FALSE(registry.FindPluginById(5).has_value());
    EXPECT_EQ(registry.FindPluginById(8), std::optional<std::string>("pid-a"));
}

TEST(PluginRegistryTest, StaleRouteIdentityCannotRemoveReplacementInstance)
{
    PluginRegistry registry;
    const PluginRegistrationResult firstRegistration =
        registry.Register(MakeClaim("pid-a", "instance-old", 9001, -1, {"func-a"}));
    const PluginRegistrationResult replacementRegistration =
        registry.Register(MakeClaim("pid-a", "instance-new", 9002, -1, {"func-a"}));
    ASSERT_TRUE(firstRegistration.IsSuccess());
    ASSERT_TRUE(replacementRegistration.IsSuccess());

    EXPECT_FALSE(registry.CompareAndEvict(firstRegistration.route.Identity()));
    const auto activeRoute = registry.FindRoute("pid-a");
    ASSERT_TRUE(activeRoute.has_value());
    EXPECT_EQ(activeRoute->instanceId, "instance-new");
    EXPECT_EQ(activeRoute->generation, replacementRegistration.route.generation);
}

TEST(PluginRegistryTest, CurrentIdentityCanUnregisterInstance)
{
    PluginRegistry registry;
    const PluginRegistrationResult registration =
        registry.Register(MakeClaim("pid-a", "instance-a", 9001, -1, {"func-a"}));
    ASSERT_TRUE(registration.IsSuccess());

    EXPECT_TRUE(registry.Unregister(registration.route.Identity()));
    EXPECT_FALSE(registry.FindRoute("pid-a").has_value());
    EXPECT_FALSE(registry.FindPluginByFunction("func-a").has_value());
}

TEST(PluginRegistryTest, CatalogConflictIsRejectedWithoutChangingRoutes)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("pid-a", "instance-a", 9001, 5, {"func-a"})).IsSuccess());

    const PluginRegistrationResult conflict = registry.Register(MakeClaim("pid-b", "instance-b", 9002, 5, {"func-b"}));

    EXPECT_EQ(conflict.status, PluginRegistrationStatus::kConflict);
    EXPECT_FALSE(registry.FindRoute("pid-b").has_value());
    EXPECT_EQ(registry.FindPluginById(5), std::optional<std::string>("pid-a"));
}

TEST(PluginRegistryTest, LegacyUnregisterCannotRemoveModernInstance)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("pid-a", "instance-a", 9001, -1, {"func-a"})).IsSuccess());

    EXPECT_FALSE(registry.UnregisterLegacy("pid-a"));
    EXPECT_TRUE(registry.FindRoute("pid-a").has_value());
}

TEST(PluginRegistryTest, LegacyRegistrationCannotReplaceModernInstance)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("pid-a", "instance-a", 9001, -1, {"func-a"})).IsSuccess());

    EXPECT_FALSE(registry.Register("pid-a", 9002, -1, {"func-a"}));
    ASSERT_TRUE(registry.FindRoute("pid-a").has_value());
    EXPECT_EQ(registry.FindRoute("pid-a")->instanceId, "instance-a");
}

TEST(PluginRegistryTest, RenewUsesMonotonicLeaseAndDelaysExpiration)
{
    PluginRegistry registry;
    PluginRegistrationClaim claim = MakeClaim("pid-a", "instance-a", 9001, -1, {"func-a"});
    claim.leaseTtl = std::chrono::milliseconds(20);
    const PluginRegistrationResult registration = registry.Register(claim);
    ASSERT_TRUE(registration.IsSuccess());

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_TRUE(registry.Renew(registration.route.Identity(), std::chrono::milliseconds(50)));
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    EXPECT_TRUE(registry.TakeExpiredRoutes().empty());

    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    const auto expiredRoutes = registry.TakeExpiredRoutes();
    ASSERT_EQ(expiredRoutes.size(), 1U);
    EXPECT_EQ(expiredRoutes.front().pluginId, "pid-a");
}

TEST(PluginRegistryTest, ExpiredIdentityCannotRenewAndReregisterGetsNewGeneration)
{
    PluginRegistry registry;
    PluginRegistrationClaim claim = MakeClaim("pid-a", "instance-a", 9001, -1, {"func-a"});
    claim.leaseTtl = std::chrono::milliseconds(5);
    const PluginRegistrationResult firstRegistration = registry.Register(claim);
    ASSERT_TRUE(firstRegistration.IsSuccess());

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(registry.Renew(firstRegistration.route.Identity(), std::chrono::milliseconds(50)));
    const PluginRegistrationResult replacementRegistration = registry.Register(claim);
    ASSERT_TRUE(replacementRegistration.IsSuccess());
    EXPECT_TRUE(replacementRegistration.IsChanged());
    EXPECT_GT(replacementRegistration.route.generation, firstRegistration.route.generation);
    EXPECT_NE(replacementRegistration.route.leaseToken, firstRegistration.route.leaseToken);
}

}  // namespace
}  // namespace dcp

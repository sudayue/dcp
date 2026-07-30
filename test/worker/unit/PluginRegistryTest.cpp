#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "Plugin/PluginRegistry.h"

namespace dcp {
namespace {

PluginRegistrationClaim MakeClaim(std::string routeKey, std::string instanceId, int port, std::int64_t pluginId,
                                  std::vector<std::string> functions)
{
    PluginRegistrationClaim claim;
    claim.routeKey = std::move(routeKey);
    claim.instanceId = std::move(instanceId);
    claim.advertisedEndpoint = "127.0.0.1:" + std::to_string(port);
    claim.pluginVersion = "1.0.0";
    const bool isHost = claim.routeKey.rfind("host/", 0) == 0;
    claim.pluginType = isHost ? "host" : "model";
    claim.metadataDigest = "digest-" + claim.routeKey;
    claim.modelInfo = isHost ? "" : "{}";
    claim.port = port;
    claim.pluginId = pluginId;
    claim.functions = std::move(functions);
    return claim;
}

TEST(PluginRegistryTest, RegistersInstanceWithoutGenerationOrLeaseToken)
{
    PluginRegistry registry;
    const PluginRegistrationResult registration =
        registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"}));

    ASSERT_TRUE(registration.IsSuccess());
    EXPECT_TRUE(registration.IsChanged());
    EXPECT_EQ(registration.route.instanceId, "instance-a");
    EXPECT_EQ(registry.Count(), 1U);
}

TEST(PluginRegistryTest, ExactRegistrationIsIdempotent)
{
    PluginRegistry registry;
    const PluginRegistrationClaim claim = MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"});
    const PluginRegistrationResult firstRegistration = registry.Register(claim);
    const PluginRegistrationResult secondRegistration = registry.Register(claim);

    ASSERT_TRUE(firstRegistration.IsSuccess());
    ASSERT_TRUE(secondRegistration.IsSuccess());
    EXPECT_FALSE(secondRegistration.IsChanged());
    EXPECT_EQ(secondRegistration.route.instanceId, firstRegistration.route.instanceId);
    EXPECT_EQ(registry.Count(), 1U);
}

TEST(PluginRegistryTest, SamePluginSupportsMultipleInstances)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"})).IsSuccess());
    ASSERT_TRUE(registry.Register(MakeClaim("host/1001", "instance-b", 9002, 1001, {"func-a"})).IsSuccess());

    EXPECT_EQ(registry.Count(), 2U);
    const auto first = registry.SelectByRouteKey("host/1001");
    const auto second = registry.SelectByRouteKey("host/1001");
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_NE(first->instanceId, second->instanceId);
}

TEST(PluginRegistryTest, RefreshRoutesUsesOneClockSampleForCleanupAndCapture)
{
    auto now = std::chrono::steady_clock::now();
    int clockReadCount = 0;
    PluginRegistryOptions options;
    options.clockNow = [&now, &clockReadCount]() {
        ++clockReadCount;
        return now;
    };
    PluginRegistry registry(options);
    ASSERT_TRUE(registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"})).IsSuccess());
    now += std::chrono::seconds(31);
    clockReadCount = 0;

    const PluginRegistryRefreshResult refreshResult = registry.RefreshRoutes();

    EXPECT_EQ(1, clockReadCount);
    ASSERT_EQ(1U, refreshResult.expiredRoutes.size());
    EXPECT_EQ("instance-a", refreshResult.expiredRoutes.front().instanceId);
    EXPECT_TRUE(refreshResult.liveRoutes.empty());
}

TEST(PluginRegistryTest, ConcurrentRegistrationKeepsAllInstancesAndIndexes)
{
    constexpr int kInstanceCount = 16;
    PluginRegistry registry;
    std::atomic<int> successCount{0};
    std::vector<std::thread> registrationThreads;
    registrationThreads.reserve(kInstanceCount);

    for (int index = 0; index < kInstanceCount; ++index) {
        registrationThreads.emplace_back([&registry, &successCount, index]() {
            const PluginRegistrationResult result = registry.Register(
                MakeClaim("host/1001", "instance-" + std::to_string(index), 9000 + index, 1001, {"func-a"}));
            if (result.IsSuccess()) {
                successCount.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto& registrationThread : registrationThreads) {
        registrationThread.join();
    }

    EXPECT_EQ(kInstanceCount, successCount.load(std::memory_order_relaxed));
    EXPECT_EQ(static_cast<std::size_t>(kInstanceCount), registry.Count());
    EXPECT_EQ(static_cast<std::size_t>(kInstanceCount), registry.ListAll().size());
    EXPECT_TRUE(registry.SelectByRouteKey("host/1001").has_value());
    EXPECT_EQ(std::optional<std::string>("host/1001"), registry.FindRouteKeyByFunction("func-a"));
}

TEST(PluginRegistryTest, RouteRemainsUntilLastInstanceDisappears)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"})).IsSuccess());
    ASSERT_TRUE(registry.Register(MakeClaim("host/1001", "instance-b", 9002, 1001, {"func-a"})).IsSuccess());

    ASSERT_TRUE(registry.Unregister("host/1001", "instance-a"));
    ASSERT_TRUE(registry.SelectByRouteKey("host/1001").has_value());
    EXPECT_EQ(std::optional<std::string>("host/1001"), registry.FindRouteKeyByFunction("func-a"));

    ASSERT_TRUE(registry.Unregister("host/1001", "instance-b"));
    EXPECT_FALSE(registry.SelectByRouteKey("host/1001").has_value());
    EXPECT_FALSE(registry.FindRouteKeyByFunction("func-a").has_value());
}

TEST(PluginRegistryTest, ReusingInstanceIdWithDifferentRouteKeyIsRejected)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"})).IsSuccess());

    const PluginRegistrationResult conflict =
        registry.Register(MakeClaim("host/1002", "instance-a", 9002, 1002, {"func-b"}));

    EXPECT_EQ(conflict.status, PluginRegistrationStatus::kConflict);
    EXPECT_FALSE(registry.FindRoute("host/1002").has_value());
    EXPECT_EQ(registry.Count(), 1U);
}

TEST(PluginRegistryTest, SamePluginRequiresStableDescriptorAcrossInstances)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("model/5", "instance-a", 9001, 5, {"func-a"})).IsSuccess());

    PluginRegistrationClaim conflictingClaim = MakeClaim("model/5", "instance-b", 9002, 5, {"func-b"});
    const PluginRegistrationResult conflict = registry.Register(conflictingClaim);

    EXPECT_EQ(conflict.status, PluginRegistrationStatus::kConflict);
    EXPECT_EQ(registry.ResolveModelRouteKey(5), std::optional<std::string>("model/5"));
    EXPECT_FALSE(registry.ResolveModelRouteKey(8).has_value());
}

TEST(PluginRegistryTest, DifferentRoutesCannotClaimSameCapability)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"calculate"})).IsSuccess());

    const PluginRegistrationResult conflict =
        registry.Register(MakeClaim("host/1002", "instance-b", 9002, 1002, {"calculate"}));

    EXPECT_EQ(PluginRegistrationStatus::kConflict, conflict.status);
    EXPECT_EQ("capability 已被其他 route_key 占用", conflict.message);
    EXPECT_FALSE(registry.FindRoute("host/1002").has_value());
    EXPECT_EQ(std::optional<std::string>("host/1001"), registry.FindRouteKeyByFunction("calculate"));
}

TEST(PluginRegistryTest, RenewedLeaseFencesStaleHealthProbeResult)
{
    PluginRegistry registry;
    const PluginRegistrationResult registration =
        registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"}));
    ASSERT_TRUE(registration.IsSuccess());
    const PluginInstanceSnapshot staleInstanceSnapshot = registration.route.Snapshot();

    ASSERT_TRUE(registry.Renew("host/1001", "instance-a", std::chrono::milliseconds(50)));
    EXPECT_FALSE(registry.CompareAndEvict(staleInstanceSnapshot));
    EXPECT_TRUE(registry.FindInstance("instance-a").has_value());
}

TEST(PluginRegistryTest, MatchingPluginAndInstanceCanUnregister)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"})).IsSuccess());

    EXPECT_TRUE(registry.Unregister("host/1001", "instance-a"));
    EXPECT_FALSE(registry.FindInstance("instance-a").has_value());
    EXPECT_FALSE(registry.FindRouteKeyByFunction("func-a").has_value());
}

TEST(PluginRegistryTest, MismatchedPluginRouteIsRejectedWithoutChangingRoutes)
{
    PluginRegistry registry;
    ASSERT_TRUE(registry.Register(MakeClaim("model/5", "instance-a", 9001, 5, {"func-a"})).IsSuccess());

    const PluginRegistrationResult rejected =
        registry.Register(MakeClaim("model/6", "instance-b", 9002, 5, {"func-b"}));

    EXPECT_EQ(rejected.status, PluginRegistrationStatus::kInvalid);
    EXPECT_FALSE(registry.FindRoute("model/6").has_value());
    EXPECT_EQ(registry.ResolveModelRouteKey(5), std::optional<std::string>("model/5"));
}

TEST(PluginRegistryTest, RejectsInvalidPluginMetadata)
{
    PluginRegistry registry;
    PluginRegistrationClaim hostWithModel = MakeClaim("host-a", "instance-a", 9001, 7, {"func-a"});
    hostWithModel.pluginType = "host";
    hostWithModel.modelInfo.clear();
    PluginRegistrationClaim modelWithoutDescription = MakeClaim("model-a", "instance-b", 9002, 8, {"func-b"});
    modelWithoutDescription.modelInfo.clear();
    PluginRegistrationClaim unknownType = MakeClaim("unknown-a", "instance-c", 9003, 1001, {"func-c"});
    unknownType.pluginType = "unknown";

    EXPECT_EQ(registry.Register(hostWithModel).status, PluginRegistrationStatus::kInvalid);
    EXPECT_EQ(registry.Register(modelWithoutDescription).status, PluginRegistrationStatus::kInvalid);
    EXPECT_EQ(registry.Register(unknownType).status, PluginRegistrationStatus::kInvalid);
    EXPECT_EQ(registry.Count(), 0U);
}

TEST(PluginRegistryTest, RenewDelaysExpiration)
{
    PluginRegistry registry;
    PluginRegistrationClaim claim = MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"});
    claim.leaseTtl = std::chrono::milliseconds(20);
    ASSERT_TRUE(registry.Register(claim).IsSuccess());

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    ASSERT_TRUE(registry.Renew("host/1001", "instance-a", std::chrono::milliseconds(50)));
    std::this_thread::sleep_for(std::chrono::milliseconds(25));
    EXPECT_TRUE(registry.TakeExpiredRoutes().empty());

    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    const auto expiredRoutes = registry.TakeExpiredRoutes();
    ASSERT_EQ(expiredRoutes.size(), 1U);
    EXPECT_EQ(expiredRoutes.front().instanceId, "instance-a");
}

TEST(PluginRegistryTest, ExpiredInstanceCannotRenewButCanReregister)
{
    PluginRegistry registry;
    PluginRegistrationClaim claim = MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"});
    claim.leaseTtl = std::chrono::milliseconds(5);
    ASSERT_TRUE(registry.Register(claim).IsSuccess());

    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_FALSE(registry.Renew("host/1001", "instance-a", std::chrono::milliseconds(50)));
    const PluginRegistrationResult registration = registry.Register(claim);
    EXPECT_TRUE(registration.IsSuccess());
    EXPECT_TRUE(registration.IsChanged());
}

TEST(PluginRegistryTest, EvictsOnlyAfterConfiguredHealthFailureThreshold)
{
    PluginRegistry registry;
    const PluginRegistrationResult registration =
        registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"}));
    ASSERT_TRUE(registration.IsSuccess());

    EXPECT_FALSE(registry.RecordHealthFailure(registration.route.Snapshot(), 2).has_value());
    const auto currentRoute = registry.FindInstance("instance-a");
    ASSERT_TRUE(currentRoute.has_value());
    const auto evictedRoute = registry.RecordHealthFailure(currentRoute->Snapshot(), 2);
    ASSERT_TRUE(evictedRoute.has_value());
    EXPECT_EQ(evictedRoute->instanceId, "instance-a");
    EXPECT_EQ(registry.Count(), 0U);
}

TEST(PluginRegistryTest, HealthSuccessClearsFailureCount)
{
    PluginRegistry registry;
    const PluginRegistrationResult registration =
        registry.Register(MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"}));
    ASSERT_TRUE(registration.IsSuccess());

    EXPECT_FALSE(registry.RecordHealthFailure(registration.route.Snapshot(), 2).has_value());
    const auto failedOnce = registry.FindInstance("instance-a");
    ASSERT_TRUE(failedOnce.has_value());
    EXPECT_TRUE(registry.RecordHealthSuccess(failedOnce->Snapshot()));
    const auto healthy = registry.FindInstance("instance-a");
    ASSERT_TRUE(healthy.has_value());
    EXPECT_FALSE(registry.RecordHealthFailure(healthy->Snapshot(), 2).has_value());
    EXPECT_EQ(registry.Count(), 1U);
}

TEST(PluginRegistryTest, HealthSuccessDoesNotExtendLease)
{
    PluginRegistry registry;
    PluginRegistrationClaim claim = MakeClaim("host/1001", "instance-a", 9001, 1001, {"func-a"});
    claim.leaseTtl = std::chrono::milliseconds(50);
    const PluginRegistrationResult registration = registry.Register(claim);
    ASSERT_TRUE(registration.IsSuccess());

    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    ASSERT_TRUE(registry.RecordHealthSuccess(registration.route.Snapshot()));
    std::this_thread::sleep_for(std::chrono::milliseconds(25));

    const auto expiredRoutes = registry.TakeExpiredRoutes();
    ASSERT_EQ(1U, expiredRoutes.size());
    EXPECT_EQ("instance-a", expiredRoutes.front().instanceId);
}

}  // namespace
}  // namespace dcp

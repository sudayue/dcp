/**
 * @file ExecutionContractTest.cpp
 * @brief 内部执行合同测试
 */

#include <array>
#include <stdexcept>
#include <string>

#include <gtest/gtest.h>

#include "common/Execution/ExecutionContract.h"

namespace {

using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionOutcome;
using dcp::execution_contract::RouteKey;

TEST(ExecutionContract, RouteKeyParsePreservesProtocolValidationSyntax)
{
    const std::array<std::string, 5> validRouteKeys{"a", "model/0", "route_planner", "segment-a/segment_b",
                                                    std::string(64, 'a') + "/" + std::string(63, 'b')};
    const std::array<std::string, 8> invalidRouteKeys{"",         "Model/0",  "model.0",    "model//0",
                                                      "/model/0", "model/0/", "model/../0", std::string(129, 'a')};

    for (const auto& routeKey : validRouteKeys) {
        const auto parsed = RouteKey::Parse(routeKey);
        ASSERT_TRUE(parsed.has_value()) << routeKey;
        EXPECT_EQ(parsed->Value(), routeKey);
    }
    for (const auto& routeKey : invalidRouteKeys) {
        EXPECT_FALSE(RouteKey::Parse(routeKey).has_value()) << routeKey;
    }
}

TEST(ExecutionContract, RouteKeyFromPluginKeyUsesStableIdentityFormat)
{
    EXPECT_EQ(RouteKey::FromPluginKey({dcp::PluginType::kModel, "acoustic", 12}).Value(), "model/acoustic/12");
    EXPECT_EQ(RouteKey::FromPluginKey({dcp::PluginType::kModel, "", 12}).Value(), "model/12");
    EXPECT_EQ(RouteKey::FromPluginKey({dcp::PluginType::kHost, "", 12}).Value(), "host/12");
    EXPECT_THROW(RouteKey::FromPluginKey({dcp::PluginType::kModel, "invalid/path", 12}), std::invalid_argument);
}

TEST(ExecutionContract, RouteKeyHasStableValueOrdering)
{
    const auto first = RouteKey::Parse("host/1");
    const auto second = RouteKey::Parse("model/1");
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(second.has_value());
    EXPECT_EQ(*first, *first);
    EXPECT_LT(*first, *second);
}

TEST(ExecutionContract, SuccessfulOutcomeOwnsOnlySuccessfulResult)
{
    const ExecutionOutcome outcome = ExecutionOutcome::Succeeded(R"({"result":1})", "完成");

    EXPECT_TRUE(outcome.IsSucceeded());
    EXPECT_EQ(outcome.Code(), ExecutionCode::kSucceeded);
    EXPECT_EQ(outcome.ResultJson(), R"({"result":1})");
    EXPECT_EQ(outcome.Message(), "完成");
}

TEST(ExecutionContract, FailedOutcomesRejectSuccessCodeAndNeverCarryResult)
{
    const std::array<ExecutionCode, 8> failureCodes{
        ExecutionCode::kInvalidArgument,  ExecutionCode::kNotFound, ExecutionCode::kUnavailable,
        ExecutionCode::kExecutionFailed,  ExecutionCode::kTimeout,  ExecutionCode::kTransportFailure,
        ExecutionCode::kInstanceMismatch, ExecutionCode::kInternal,
    };

    for (const auto code : failureCodes) {
        const ExecutionOutcome outcome = ExecutionOutcome::Failed(code, "失败");
        EXPECT_FALSE(outcome.IsSucceeded());
        EXPECT_EQ(outcome.Code(), code);
        EXPECT_TRUE(outcome.ResultJson().empty());
        EXPECT_EQ(outcome.Message(), "失败");
    }
    EXPECT_THROW(ExecutionOutcome::Failed(ExecutionCode::kSucceeded, "非法"), std::invalid_argument);
}

}  // namespace

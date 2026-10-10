/**
 * @file ExecutionContractTest.cpp
 * @brief 内部执行合同测试
 */

#include <algorithm>
#include <array>
#include <iterator>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/ExecutionContract.h"

namespace {
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;

using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionOutcome;
ExecutionOutcome Success(std::string bytes, std::string message = {})
{
    return ExecutionOutcome::Succeeded(
        {"test.output", 1, dcp::execution_contract::PayloadEncoding::kJson, std::move(bytes)}, std::move(message),
        {{"test.model", "1.0", std::string(64, 'a')}, "solve", "11111111-1111-4111-8111-111111111111"}
    );
}

TEST(ExecutionContract, PayloadTransitionsKeepOneSchemaAndRejectMismatchedReferenceOrBytes)
{
    using dcp::execution_contract::ExecutionPayload;
    using dcp::execution_contract::PayloadEncoding;
    const dcp::PayloadSchema schema{"test.data", 2, PayloadEncoding::kProtobuf};
    ExecutionPayload payload(schema, "abc");
    dcp::data::DataReference reference{
        "11111111-1111-4111-8111-111111111111",
        "22222222-2222-4222-8222-222222222222",
        "33333333-3333-4333-8333-333333333333",
        schema,
        3,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    };
    auto mismatched = reference;
    ++mismatched.schema.version;
    EXPECT_THROW(payload.Externalize(mismatched), std::invalid_argument);
    EXPECT_EQ(payload.InlineData(), "abc");
    mismatched = reference;
    ++mismatched.length;
    EXPECT_THROW(payload.Externalize(mismatched), std::invalid_argument);
    payload.Externalize(reference);
    EXPECT_FALSE(payload.IsInline());
    EXPECT_EQ(payload.Schema(), schema);
    EXPECT_EQ(payload.ByteSize(), 3U);
    ASSERT_NE(payload.Reference(), nullptr);
    EXPECT_EQ(*payload.Reference(), reference);
    EXPECT_THROW(payload.SetInlineSchema({"other.data", 1}), std::bad_variant_access);
    EXPECT_THROW(payload.Materialize("ab"), std::invalid_argument);
    EXPECT_FALSE(payload.IsInline());
    payload.Materialize("abc");
    EXPECT_EQ(payload.Schema(), schema);
    const auto* inlinePayload = payload.Inline();
    ASSERT_NE(inlinePayload, nullptr);
    EXPECT_EQ(std::move(payload).TakeInlineData(), "abc");
    EXPECT_TRUE(inlinePayload->bytes.empty());
    EXPECT_EQ(inlinePayload->schema, schema);
}

TEST(ExecutionContract, ConsumptionTransferPreservesReferenceAndRequiresExplicitMaterialization)
{
    using dcp::execution_contract::ExecutionPayload;
    using dcp::execution_contract::PayloadEncoding;
    static_assert(!std::is_copy_constructible_v<ExecutionPayload>);
    static_assert(!std::is_copy_assignable_v<ExecutionPayload>);
    const dcp::PayloadSchema schema{"test.data", 2, PayloadEncoding::kProtobuf};
    const dcp::data::DataReference reference{
        "11111111-1111-4111-8111-111111111111",
        "22222222-2222-4222-8222-222222222222",
        "33333333-3333-4333-8333-333333333333",
        schema,
        3,
        "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
    };
    const std::string token(64, 'b');
    ExecutionPayload payload(schema, "abc");
    EXPECT_EQ(payload.Reference(), nullptr);
    EXPECT_EQ(payload.ConsumptionToken(), nullptr);
    EXPECT_FALSE(payload.TakeConsumption());
    EXPECT_THROW(payload.MakeReadOnlyReference(), std::invalid_argument);
    EXPECT_THROW(payload.Materialize("abc"), std::bad_variant_access);

    const std::array<dcp::PayloadSchema, 3> mismatchedSchemas{
        dcp::PayloadSchema{"other.data", 2, PayloadEncoding::kProtobuf},
        dcp::PayloadSchema{"test.data", 3, PayloadEncoding::kProtobuf},
        dcp::PayloadSchema{"test.data", 2, PayloadEncoding::kJson}
    };
    for (const auto& mismatchedSchema : mismatchedSchemas) {
        auto mismatched = reference;
        mismatched.schema = mismatchedSchema;
        EXPECT_THROW(payload.Externalize(dcp::data::DataConsumption{mismatched, token}), std::invalid_argument);
        EXPECT_EQ(payload.Schema(), schema);
        EXPECT_EQ(payload.InlineData(), "abc");
    }
    auto wrongLength = reference;
    ++wrongLength.length;
    EXPECT_THROW(payload.Externalize(dcp::data::DataConsumption{wrongLength, token}), std::invalid_argument);
    EXPECT_TRUE(payload.IsInline());

    payload.Externalize(dcp::data::DataConsumption{reference, token});
    ExecutionPayload moved(std::move(payload));
    ASSERT_NE(moved.Reference(), nullptr);
    EXPECT_EQ(&moved.Schema(), &moved.Reference()->schema);
    EXPECT_EQ(moved.ByteSize(), 3U);
    ASSERT_NE(moved.ConsumptionToken(), nullptr);
    EXPECT_EQ(*moved.ConsumptionToken(), token);
    EXPECT_THROW(moved.Materialize("abc"), std::invalid_argument);
    auto readonly = moved.MakeReadOnlyReference();
    EXPECT_EQ(*readonly.Reference(), reference);
    EXPECT_EQ(readonly.ConsumptionToken(), nullptr);

    auto consumption = moved.TakeConsumption();
    ASSERT_TRUE(consumption);
    EXPECT_EQ(consumption->reference, reference);
    EXPECT_EQ(consumption->token, token);
    EXPECT_EQ(*moved.Reference(), reference);
    EXPECT_EQ(moved.Schema(), schema);
    EXPECT_EQ(moved.ConsumptionToken(), nullptr);
    EXPECT_FALSE(moved.TakeConsumption());
    moved.Materialize("abc");
    ASSERT_NE(moved.Inline(), nullptr);
    EXPECT_EQ(&moved.Schema(), &moved.Inline()->schema);
    EXPECT_EQ(moved.InlineData(), "abc");
    EXPECT_EQ(moved.Reference(), nullptr);
}

TEST(ExecutionContract, FrozenTargetsSelectExactReleaseWithoutWildcardMatching)
{
    using dcp::PluginRelease;
    const PluginRelease selected{"test.model", "2.0", std::string(64, 'b')};
    const std::vector<PluginRelease> releases{
        {"test.model", "1.0", std::string(64, 'a')},
        {"test.model", "2.0", std::string(64, 'a')},
        {"other.model", "2.0", std::string(64, 'b')},
        selected
    };
    const auto found = std::find(releases.begin(), releases.end(), selected);
    ASSERT_NE(found, releases.end());
    EXPECT_EQ(std::distance(releases.begin(), found), 3);
    EXPECT_FALSE(*found != selected);
    EXPECT_TRUE(releases.front() != selected);
    // 空字段只在显式依赖规则中有通配含义，完整值比较不能接受未冻结的发布。
    EXPECT_EQ(std::find(releases.begin(), releases.end(), PluginRelease{"test.model", {}, {}}), releases.end());
}

TEST(ExecutionContract, SuccessfulOutcomeOwnsOnlySuccessfulResult)
{
    const ExecutionOutcome outcome = Success(R"({"result":1})", "完成");

    EXPECT_TRUE(outcome.IsSucceeded());
    EXPECT_EQ(outcome.Code(), ExecutionCode::kSucceeded);
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).result.InlineData(), R"({"result":1})");
    EXPECT_EQ(outcome.message, "完成");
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
        EXPECT_TRUE(std::holds_alternative<ExecutionFailure>(outcome.value));
        EXPECT_EQ(outcome.Code(), code);
        EXPECT_FALSE(outcome.IsSucceeded());
        EXPECT_EQ(outcome.message, "失败");
    }
    EXPECT_THROW(ExecutionOutcome::Failed(ExecutionCode::kSucceeded, "非法"), std::invalid_argument);
}

TEST(ExecutionContract, FailureDiagnosticsCannotBecomeSuccessfulResult)
{
    auto outcome = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "超时", std::string("A\0Z", 3), 17, true);
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).fact, dcp::execution_contract::ExecutionFact::kMayContinue);
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).diagnostics, std::string("A\0Z", 3));
    EXPECT_EQ(std::get<ExecutionFailure>(outcome.value).externalCode, 17);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_TRUE(std::move(outcome).TakeResultData().empty());
    const auto succeeded = Success("{}");
    EXPECT_FALSE(succeeded.ExecutionMayContinue());
}

TEST(ExecutionContract, NotStartedProofCannotCoexistWithSuccessOrPossibleContinuation)
{
    using dcp::execution_contract::ExecutionFact;
    auto success = Success("{}");
    EXPECT_THROW(success.ConfirmNotStarted(), std::invalid_argument);
    auto running = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "超时", {}, std::nullopt, true);
    EXPECT_THROW(running.ConfirmNotStarted(), std::invalid_argument);
    const auto rejected = ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "未派发");
    EXPECT_EQ(std::get<ExecutionFailure>(rejected.value).fact, ExecutionFact::kNotStarted);
    EXPECT_TRUE(rejected.WasNotStarted());
    EXPECT_FALSE(rejected.ExecutionMayContinue());
    EXPECT_FALSE(running.WasNotStarted());
}

}  // namespace

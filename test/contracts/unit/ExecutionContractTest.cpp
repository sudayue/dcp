/**
 * @file ExecutionContractTest.cpp
 * @brief 内部执行合同测试
 */

#include <algorithm>
#include <array>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "contracts/ExecutionContract.h"

namespace {

using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionOutcome;

TEST(ExecutionContract, FrozenTargetsSelectExactReleaseWithoutWildcardMatching)
{
    using dcp::execution_contract::ExecutionTarget;
    const ExecutionTarget selected{"test.model", "2.0", std::string(64, 'b')};
    const std::vector<ExecutionTarget> releases{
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
    EXPECT_EQ(std::find(releases.begin(), releases.end(), ExecutionTarget{"test.model", {}, {}}), releases.end());
}

TEST(ExecutionContract, PreparesActualReceiptAndChecksCandidateBeforeSubmission)
{
    const dcp::PluginSelection selected{"test.model", "1.0", std::string(64, 'a'), "solve", {"test.input", 1}};
    const dcp::PayloadSchema output{"test.output", 1};
    const std::string instanceId = "11111111-1111-4111-8111-111111111111";
    const auto prepared = dcp::execution_contract::PrepareExecutionResult(
        ExecutionOutcome::Succeeded("{}"), selected, output, instanceId
    );
    EXPECT_TRUE(prepared.IsSucceeded());
    EXPECT_EQ(prepared.Result().schemaId, output.id);
    EXPECT_EQ(prepared.ResultData(), "{}");
    const auto& receipt = prepared.Receipt();
    ASSERT_TRUE(receipt);
    if (!receipt) {
        return;
    }
    EXPECT_EQ(receipt->pluginInstanceId, instanceId);
    EXPECT_EQ(receipt->target.packageDigest, selected.packageDigest);
    const auto foreign = dcp::execution_contract::PrepareExecutionResult(
        prepared, selected, output, "22222222-2222-4222-8222-222222222222"
    );
    EXPECT_EQ(foreign.Code(), ExecutionCode::kInstanceMismatch);
    EXPECT_TRUE(foreign.ExecutionMayContinue());
    const auto invalid = dcp::execution_contract::PrepareExecutionResult(
        ExecutionOutcome::Succeeded({"wrong.output", 1, dcp::execution_contract::PayloadEncoding::kJson, "{}"}),
        selected, output, instanceId
    );
    EXPECT_EQ(invalid.Code(), ExecutionCode::kInternal);
    const auto rejected = dcp::execution_contract::PrepareExecutionResult(
        ExecutionOutcome::Rejected(ExecutionCode::kUnavailable, "未派发"), selected, output, instanceId
    );
    EXPECT_TRUE(rejected.WasNotStarted());
}

TEST(ExecutionContract, SuccessfulOutcomeOwnsOnlySuccessfulResult)
{
    const ExecutionOutcome outcome = ExecutionOutcome::Succeeded(R"({"result":1})", "完成");

    EXPECT_TRUE(outcome.IsSucceeded());
    EXPECT_EQ(outcome.Code(), ExecutionCode::kSucceeded);
    EXPECT_EQ(outcome.ResultData(), R"({"result":1})");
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
        EXPECT_TRUE(outcome.ResultData().empty());
        EXPECT_EQ(outcome.Message(), "失败");
    }
    EXPECT_THROW(ExecutionOutcome::Failed(ExecutionCode::kSucceeded, "非法"), std::invalid_argument);
}

TEST(ExecutionContract, FailureDiagnosticsCannotBecomeSuccessfulResult)
{
    auto outcome = ExecutionOutcome::Failed(ExecutionCode::kTimeout, "超时", std::string("A\0Z", 3), 17, true);
    EXPECT_FALSE(outcome.IsSucceeded());
    EXPECT_TRUE(outcome.ResultData().empty());
    EXPECT_EQ(outcome.Diagnostics(), std::string("A\0Z", 3));
    EXPECT_EQ(outcome.ExternalCode(), 17);
    EXPECT_TRUE(outcome.ExecutionMayContinue());
    EXPECT_TRUE(std::move(outcome).TakeResultData().empty());
    const auto succeeded = ExecutionOutcome::Succeeded("{}");
    EXPECT_TRUE(succeeded.Diagnostics().empty());
    EXPECT_FALSE(succeeded.ExternalCode());
    EXPECT_FALSE(succeeded.ExecutionMayContinue());
}

}  // namespace

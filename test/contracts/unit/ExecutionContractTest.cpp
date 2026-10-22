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

#include "contracts/ExecutionCall.h"
#include "contracts/ExecutionOutcome.h"
#include "contracts/ExecutionState.h"

namespace {
using dcp::execution_contract::ExecutionFact;
using dcp::execution_contract::ExecutionFailure;
using dcp::execution_contract::ExecutionSuccess;

using dcp::execution_contract::ExecutionCode;
using dcp::execution_contract::ExecutionOutcome;
ExecutionOutcome Success(std::string bytes, std::string message = {})
{
    return ExecutionOutcome::Succeeded(
        dcp::execution_contract::PayloadEncoding::kJson, std::move(bytes), std::move(message),
        {{"test.model", "1.0"}, "solve", "11111111-1111-4111-8111-111111111111"}
    );
}

TEST(ExecutionContract, FrozenTargetsSelectExactReleaseWithoutWildcardMatching)
{
    using dcp::PluginRelease;
    const PluginRelease selected{"test.model", "2.0"};
    const std::vector<PluginRelease> releases{{"test.model", "1.0"}, {"other.model", "2.0"}, selected};
    const auto found = std::find(releases.begin(), releases.end(), selected);
    ASSERT_NE(found, releases.end());
    EXPECT_EQ(std::distance(releases.begin(), found), 2);
    EXPECT_FALSE(*found != selected);
    EXPECT_TRUE(releases.front() != selected);
    // 空字段只在显式依赖规则中有通配含义，完整值比较不能接受未冻结的发布。
    EXPECT_EQ(std::find(releases.begin(), releases.end(), PluginRelease{"test.model", {}}), releases.end());
}

TEST(ExecutionContract, CompleteReportsCompareEveryDeliveryAndFailureField)
{
    using dcp::TaskDelivered;
    using dcp::TaskReport;
    using dcp::execution_contract::PayloadEncoding;
    const TaskReport delivered{
        TaskDelivered{PayloadEncoding::kJson, 17, {{"test.model", "1.0"}, "solve", "instance"}}, "完成"
    };
    EXPECT_EQ(delivered, delivered);
    EXPECT_FALSE(delivered != delivered);

    std::vector<TaskReport> changed(8, delivered);
    std::get<TaskDelivered>(changed[0].value).encoding = PayloadEncoding::kBinary;
    std::get<TaskDelivered>(changed[1].value).size += 1;
    std::get<TaskDelivered>(changed[2].value).receipt.target.pluginId = "other.model";
    std::get<TaskDelivered>(changed[3].value).receipt.target.version = "2.0";
    std::get<TaskDelivered>(changed[4].value).receipt.operation = "other";
    std::get<TaskDelivered>(changed[5].value).receipt.pluginInstanceId = "other-instance";
    changed[6].message = "另一说明";
    changed[7] = TaskReport::Failed(ExecutionCode::kTimeout, "完成");
    for (const auto& report : changed) {
        EXPECT_NE(delivered, report);
        EXPECT_NE(report, delivered);
        EXPECT_FALSE(report == delivered);
    }

    const TaskReport failed{
        ExecutionFailure::Create(ExecutionCode::kTimeout, "诊断", 19, ExecutionFact::kMayContinue), "超时"
    };
    EXPECT_EQ(failed, failed);
    EXPECT_FALSE(failed != failed);
    changed.assign(5, failed);
    std::get<ExecutionFailure>(changed[0].value).code = ExecutionCode::kTransportFailure;
    std::get<ExecutionFailure>(changed[1].value).diagnostics = "其他诊断";
    std::get<ExecutionFailure>(changed[2].value).externalCode.reset();
    std::get<ExecutionFailure>(changed[3].value).fact = ExecutionFact::kNotStarted;
    changed[4].message = "另一说明";
    for (const auto& report : changed) {
        EXPECT_NE(failed, report);
        EXPECT_NE(report, failed);
        EXPECT_FALSE(report == failed);
    }
}

TEST(ExecutionContract, SuccessfulOutcomeOwnsOnlySuccessfulResult)
{
    const ExecutionOutcome outcome = Success(R"({"result":1})", "完成");

    EXPECT_TRUE(outcome.IsSucceeded());
    EXPECT_EQ(outcome.Code(), ExecutionCode::kSucceeded);
    EXPECT_EQ(std::get<ExecutionSuccess>(outcome.value).resultData, R"({"result":1})");
    EXPECT_EQ(outcome.message, "完成");
}

TEST(ExecutionContract, FailedOutcomesRejectSuccessCodeAndNeverCarryResult)
{
    const std::array<ExecutionCode, 11> failureCodes{
        ExecutionCode::kInvalidArgument,  ExecutionCode::kNotFound,      ExecutionCode::kUnavailable,
        ExecutionCode::kExecutionFailed,  ExecutionCode::kTimeout,       ExecutionCode::kTransportFailure,
        ExecutionCode::kInstanceMismatch, ExecutionCode::kInternal,      ExecutionCode::kCancelled,
        ExecutionCode::kStopping,         ExecutionCode::kNotDispatched,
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

TEST(ExecutionContract, DirectOwnedBytesMoveWithoutCopyingAndPreserveEncoding)
{
    using dcp::execution_contract::ExecutionRequest;
    static_assert(!std::is_copy_constructible_v<ExecutionRequest>);
    static_assert(!std::is_copy_constructible_v<ExecutionSuccess>);
    static_assert(!std::is_copy_constructible_v<ExecutionOutcome>);
    static_assert(std::is_nothrow_move_constructible_v<ExecutionRequest>);
    ExecutionRequest request{"request", "solve", std::string("a\0b", 3)};
    ExecutionRequest moved(std::move(request));
    EXPECT_EQ(moved.inputData, std::string("a\0b", 3));
    auto outcome = Success(std::move(moved.inputData));
    const auto& success = std::get<ExecutionSuccess>(outcome.value);
    EXPECT_EQ(std::move(outcome).TakeResultData(), std::string("a\0b", 3));
    EXPECT_TRUE(success.resultData.empty());
    EXPECT_EQ(success.resultEncoding, dcp::PayloadEncoding::kJson);
    EXPECT_FALSE(dcp::execution_contract::ValidateExecutionReceipt(success.receipt));
}
TEST(ExecutionContract, FormalSuccessRejectsUnspecifiedEncoding)
{
    const auto receipt = std::get<ExecutionSuccess>(Success("").value).receipt;
    EXPECT_THROW(
        ExecutionOutcome::Succeeded(dcp::PayloadEncoding::kUnspecified, "", "", receipt), std::invalid_argument
    );
}

TEST(ExecutionContractTest, FailureConstructionPreservesDiagnosticsAndRejectsConflictingFacts)
{
    auto failure = ExecutionFailure::Create(ExecutionCode::kExecutionFailed, "诊断", 42, ExecutionFact::kMayContinue);
    EXPECT_EQ(failure.diagnostics, "诊断");
    EXPECT_EQ(failure.externalCode, 42);
    EXPECT_THROW(failure.ConfirmNotStarted(), std::invalid_argument);
    EXPECT_EQ(failure.fact, ExecutionFact::kMayContinue);
    EXPECT_THROW(ExecutionFailure::Create(ExecutionCode::kSucceeded), std::invalid_argument);
    // 刻意构造边界之外的枚举，验证失败事实不会被静默接受。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    const auto unknownFact = static_cast<ExecutionFact>(999);
    EXPECT_THROW(
        ExecutionFailure::Create(ExecutionCode::kInternal, {}, std::nullopt, unknownFact), std::invalid_argument
    );
    auto rejected = ExecutionFailure::Create(ExecutionCode::kCancelled);
    rejected.ConfirmNotStarted();
    EXPECT_EQ(rejected.fact, ExecutionFact::kNotStarted);
}

TEST(ExecutionContractTest, FailureFactoriesRejectUnknownCodes)
{
    for (const auto number : {-1, 999}) {
        // 信任边界之外的显式枚举转换也不能建立正式失败值。
        // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
        const auto code = static_cast<ExecutionCode>(number);
        EXPECT_THROW(ExecutionFailure::Create(code), std::invalid_argument);
        EXPECT_THROW(ExecutionOutcome::Failed(code, "未知状态"), std::invalid_argument);
        EXPECT_THROW(ExecutionOutcome::Rejected(code, "未知状态"), std::invalid_argument);
        EXPECT_THROW(dcp::TaskReport::Failed(code, "未知状态"), std::invalid_argument);
    }
}

TEST(ExecutionContractTest, ReceiptOperationHasTheSameByteBoundaryAsPublishedOperations)
{
    auto receipt = std::get<ExecutionSuccess>(Success("").value).receipt;
    receipt.operation.assign(128, 'o');
    EXPECT_FALSE(dcp::execution_contract::ValidateExecutionReceipt(receipt));
    auto outcome = ExecutionOutcome::Succeeded(dcp::PayloadEncoding::kJson, "", "", receipt);
    EXPECT_TRUE(outcome.IsSucceeded());
    EXPECT_TRUE(std::get<ExecutionSuccess>(outcome.value).resultData.empty());
    for (const auto size : {0U, 129U}) {
        receipt.operation.assign(size, 'o');
        EXPECT_TRUE(dcp::execution_contract::ValidateExecutionReceipt(receipt));
        EXPECT_THROW(ExecutionOutcome::Succeeded(dcp::PayloadEncoding::kJson, "", "", receipt), std::invalid_argument);
    }
}

TEST(ExecutionContractTest, ActivityResultsOnlyCarryPermitStateOrFailureMetadata)
{
    using dcp::execution_contract::ExecutionActivityError;
    using dcp::execution_contract::ExecutionActivityResult;
    using dcp::execution_contract::ExecutionActivityState;
    static_assert(!std::is_constructible_v<ExecutionActivityResult, ExecutionOutcome>);
    static_assert(!std::is_constructible_v<ExecutionActivityResult, ExecutionSuccess>);
    static_assert(std::is_constructible_v<ExecutionActivityResult, ExecutionActivityState>);
    const auto failure =
        ExecutionFailure::Create(ExecutionCode::kTimeout, std::string("A\0Z", 3), 17, ExecutionFact::kMayContinue);
    const ExecutionActivityResult result = ExecutionActivityError{failure, "活动许可超时"};
    const auto& error = std::get<ExecutionActivityError>(result);
    EXPECT_EQ(error.failure, failure);
    EXPECT_EQ(error.message, "活动许可超时");
}

TEST(ExecutionContractTest, TaskReportPreservesFailureFactsAndRejectsConflictingProof)
{
    auto report = dcp::TaskReport::Failed(ExecutionCode::kCancelled, "取消", "诊断", 42);
    report.ConfirmNotStarted();
    EXPECT_EQ(report.Code(), ExecutionCode::kCancelled);
    EXPECT_TRUE(report.WasNotStarted());
    EXPECT_FALSE(report.ExecutionMayContinue());
    const auto& failure = std::get<ExecutionFailure>(report.value);
    EXPECT_EQ(failure.diagnostics, "诊断");
    EXPECT_EQ(failure.externalCode, 42);
    auto continuing = dcp::TaskReport::Failed(ExecutionCode::kTimeout, "超时", {}, std::nullopt, true);
    EXPECT_THROW(continuing.ConfirmNotStarted(), std::invalid_argument);
    EXPECT_TRUE(continuing.ExecutionMayContinue());
    dcp::TaskReport delivered{
        dcp::TaskDelivered{dcp::PayloadEncoding::kJson, 0, std::get<ExecutionSuccess>(Success("").value).receipt},
        "完成"
    };
    EXPECT_TRUE(delivered.IsSucceeded());
    EXPECT_EQ(delivered.Code(), ExecutionCode::kSucceeded);
    EXPECT_THROW(delivered.ConfirmNotStarted(), std::invalid_argument);
}

}  // namespace

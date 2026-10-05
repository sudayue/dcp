#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "ResultAssembler.h"
#include "SessionBudget.h"
#include "acoustic/CalculationPlan.h"
#include "acoustic/InputContract.h"
#include "dcp/acoustic/TlRequest.h"

namespace {
using namespace dcp::acoustic;
TlRequest Request()
{
    TlRequest request;
    request.calculation.frequencyHz = 500.0;
    request.calculation.longitudeDeg = 150.0;
    request.calculation.latitudeDeg = 30.0;
    request.calculation.bearingsDeg = {90.0, 0.0, 90.0};
    request.calculation.sources = SingleSource{100.0};
    request.calculation.maxRangeM = 5000.0;
    request.calculation.rangeStepM = 500.0;
    request.calculation.depthStepM = 100.0;
    return request;
}
SectionResultMessage Result(std::size_t section, SourceRole role, double value)
{
    SectionResultMessage result;
    result.identity.calculationId = "calculation";
    result.identity.taskId = "task-" + std::to_string(section) + "-" + std::to_string(static_cast<int>(role));
    result.identity.sectionIndex = section;
    result.identity.sourceRole = role;
    result.identity.bearingDeg = section == 1 ? 0.0 : 90.0;
    result.output.frequencyHz = 500.0;
    result.output.sourceDepthM = role == SourceRole::kReceive ? 150.0 : 100.0;
    result.output.field.rangeM = {0.0, 1000.0};
    result.output.field.depthM = {0.0, 100.0};
    result.output.field.tlDb = {value, value + 1, value + 2, value + 3};
    result.output.field.minTlDb = value;
    result.output.field.displayMinTlDb = value + 0.5;
    return result;
}
CalculationPlan Plan(CalculationMode mode = CalculationMode::kSingle, std::size_t sections = 3)
{
    auto request = Request();
    if (mode == CalculationMode::kAct) {
        request.calculation.sources = ActSources{100.0, 150.0};
    } else if (mode == CalculationMode::kMix) {
        request.calculation.sources = MixSources{100.0, 150.0};
    }
    request.calculation.bearingsDeg.resize(sections);
    return std::get<CalculationPlan>(PlanCalculation(request.calculation));
}
// 模拟正式接收入口；任务索引来自固定计划，网络到达顺序不改变槽位顺序。
std::vector<std::optional<SectionResultMessage>> ReceiveSlots(
    std::vector<SectionResultMessage> results, const CalculationPlan& plan
)
{
    std::vector<std::optional<SectionResultMessage>> slots(plan.TaskCount());
    for (auto& result : results) {
        const auto source = std::find_if(plan.Sources().begin(), plan.Sources().end(), [&](const auto& planned) {
            return planned.sourceRole == result.identity.sourceRole;
        });
        EXPECT_NE(source, plan.Sources().end());
        if (source == plan.Sources().end()) {
            return slots;
        }
        const auto reference = Result(result.identity.sectionIndex, source->sourceRole, 0.0);
        const ExpectedSection expected{
            reference.identity,
            {reference.output.frequencyHz,
             source->sourceDepthM,
             {result.output.field.rangeM.front(), result.output.field.rangeM.back(), result.output.field.rangeM.size(),
              result.output.field.depthM.front(), result.output.field.depthM.back(), result.output.field.depthM.size()},
             result.output.field.effectiveParameters,
             result.output.preparation}
        };
        const auto index = expected.identity.sectionIndex * plan.Sources().size() +
                           static_cast<std::size_t>(source - plan.Sources().begin());
        EXPECT_FALSE(AcceptSectionResult(std::move(result), expected, slots.at(index)));
    }
    return slots;
}

TEST(AcousticSdkCoreTest, BudgetReservesInputAndDecodeCopiesWithoutOverflow)
{
    const std::size_t physical = 8 * (1024 * 1024 + 1024 + 1024);
    const auto oneResult = physical + 32768;
    EXPECT_TRUE(CheckResultBudget(physical, 1, 5 * oneResult - 1));
    EXPECT_FALSE(CheckResultBudget(physical, 1, 5 * oneResult));
    EXPECT_TRUE(CheckResultBudget(physical, 2, 6 * oneResult - 1));
    EXPECT_FALSE(CheckResultBudget(physical, 2, 6 * oneResult));
    EXPECT_TRUE(CheckResultBudget(std::numeric_limits<std::size_t>::max(), 1, oneResult));
    EXPECT_TRUE(CheckResultBudget(physical, std::numeric_limits<std::size_t>::max(), oneResult));
    EXPECT_EQ(kInputBufferCopies, 6U);
}
TEST(AcousticSdkCoreTest, OutOfOrderPairingPreservesRepeatedBearingsAndOriginalDbAverage)
{
    std::vector<SectionResultMessage> results;
    for (std::size_t section = 0; section < 3; ++section) {
        results.push_back(Result(section, SourceRole::kTransmit, 10.0 + static_cast<double>(section)));
        results.push_back(Result(section, SourceRole::kReceive, 20.0 + static_cast<double>(section)));
    }
    std::reverse(results.begin(), results.end());
    const auto output = AssembleResults(
        "calculation", {}, ReceiveSlots(std::move(results), Plan(CalculationMode::kAct)), Plan(CalculationMode::kAct)
    );
    ASSERT_TRUE(std::holds_alternative<TlResult>(output));
    const auto& result = std::get<TlResult>(output);
    ASSERT_EQ(result.sections.size(), 3U);
    EXPECT_EQ(result.sections[0].bearingDeg, 90.0);
    EXPECT_EQ(result.sections[1].bearingDeg, 0.0);
    EXPECT_EQ(result.sections[2].bearingDeg, 90.0);
    EXPECT_EQ(result.sections[2].tlDb, (std::vector<double>{17.0, 18.0, 19.0, 20.0}));
    EXPECT_EQ(result.sections[2].minTlDb, 17.0);
    EXPECT_EQ(result.sections[2].displayMinTlDb, 17.5);
    EXPECT_EQ(result.sections[2].sourceDepthsM, (std::vector<double>{100.0, 150.0}));
}
TEST(AcousticSdkCoreTest, AssemblerKeepsWarningsAndRejectsDifferentPairCorrections)
{
    auto transmit = Result(0, SourceRole::kTransmit, 10.0);
    transmit.output.preparation.warnings = {"声速尾部已填补"};
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    receive.output.preparation.warnings = transmit.output.preparation.warnings;
    const auto output = AssembleResults(
        "calculation", {}, ReceiveSlots({transmit, receive}, Plan(CalculationMode::kAct, 1)),
        Plan(CalculationMode::kAct, 1)
    );
    ASSERT_TRUE(std::holds_alternative<TlResult>(output));
    EXPECT_EQ(std::get<TlResult>(output).sections.front().warnings, transmit.output.preparation.warnings);
    receive.output.preparation.warnings.clear();
    EXPECT_TRUE(std::holds_alternative<CalculationError>(AssembleResults(
        "calculation", {}, ReceiveSlots({transmit, receive}, Plan(CalculationMode::kAct, 1)),
        Plan(CalculationMode::kAct, 1)
    )));
}
TEST(AcousticSdkCoreTest, AssemblerRejectsMissingSlotsAndPairCoordinates)
{
    const auto plan = Plan(CalculationMode::kMix, 1);
    auto slots = ReceiveSlots({Result(0, SourceRole::kTransmit, 10.0)}, plan);
    EXPECT_TRUE(std::holds_alternative<CalculationError>(AssembleResults("calculation", {}, std::move(slots), plan)));
    EXPECT_TRUE(std::holds_alternative<CalculationError>(AssembleResults("calculation", {}, {}, plan)));
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    // 双方各自符合已固定的请求网格，但实际坐标不同，不能逐点配对。
    receive.output.field.rangeM.back() += 1e-12;
    slots = ReceiveSlots({Result(0, SourceRole::kTransmit, 10.0), receive}, plan);
    ASSERT_TRUE(slots[0]);
    ASSERT_TRUE(slots[1]);
    EXPECT_TRUE(std::holds_alternative<CalculationError>(AssembleResults("calculation", {}, std::move(slots), plan)));
}

TEST(AcousticSdkCoreTest, SingleAssemblyMovesAcceptedPayloadWithoutAnotherArray)
{
    const auto plan = Plan(CalculationMode::kSingle, 1);
    auto slots = ReceiveSlots({Result(0, SourceRole::kSingle, 10.0)}, plan);
    const auto& accepted = slots.front();
    if (!accepted) {
        FAIL() << "Single 回执接收失败";
        return;
    }
    const auto* payload = accepted->output.field.tlDb.data();
    auto output = AssembleResults("calculation", {}, std::move(slots), plan);
    ASSERT_TRUE(std::holds_alternative<TlResult>(output));
    EXPECT_EQ(std::get<TlResult>(output).sections.front().tlDb.data(), payload);
}

TEST(AcousticSdkCoreTest, RejectsTamperedIdentitySourceParametersAxesAndPreparation)
{
    auto reference = Result(0, SourceRole::kSingle, 10.0);
    reference.output.preparation.provenance = {{"dataset", "sound_speed", "digest", 0, false}};
    reference.output.preparation.warnings = {"准备告警"};
    const ReceiverGrid grid{0.0, 1000.0, 2, 0.0, 100.0, 2};
    reference.output.field.effectiveParameters.stepM = 10.0;
    const ExpectedSection expected{
        reference.identity,
        {reference.output.frequencyHz, reference.output.sourceDepthM, grid, reference.output.field.effectiveParameters,
         reference.output.preparation}
    };
    std::optional<SectionResultMessage> accepted;
    ASSERT_FALSE(AcceptSectionResult(reference, expected, accepted));
    if (!accepted.has_value()) {
        FAIL() << "成功回执未进入会话槽位";
        return;
    }
    EXPECT_EQ(accepted->output.field.tlDb, reference.output.field.tlDb);
    const std::vector<std::function<void(SectionResultMessage&)>> corruptions{
        [](auto& value) { value.identity.calculationId += "changed"; },
        [](auto& value) { value.identity.taskId += "changed"; },
        [](auto& value) { ++value.identity.sectionIndex; },
        [](auto& value) { value.identity.sourceRole = SourceRole::kReceive; },
        [](auto& value) { value.identity.bearingDeg += 1.0; },
        [](auto& value) { value.output.frequencyHz += 1.0; },
        [](auto& value) { value.output.sourceDepthM += 1.0; },
        [](auto& value) { value.output.field.rangeM.back() += 1.0; },
        [](auto& value) { value.output.field.depthM.back() += 1.0; },
        [](auto& value) { value.output.field.effectiveParameters.stepM += 1.0; },
        [](auto& value) { value.output.field.effectiveParameters.verticalArray.phaseSign = 1; },
        [](auto& value) { value.output.preparation.provenance.front().fingerprint += "changed"; },
        [](auto& value) { value.output.preparation.preparationRule += "changed"; },
        [](auto& value) { value.output.preparation.warnings.clear(); }
    };
    EXPECT_TRUE(AcceptSectionResult(reference, expected, accepted));
    for (const auto& corrupt : corruptions) {
        auto value = reference;
        corrupt(value);
        std::optional<SectionResultMessage> rejected;
        EXPECT_TRUE(AcceptSectionResult(value, expected, rejected));
        EXPECT_FALSE(rejected);
        EXPECT_TRUE(AcceptSectionResult(std::move(value), expected, accepted));
        if (!accepted.has_value()) {
            FAIL() << "拒绝回执清除了已接收槽位";
            return;
        }
        EXPECT_EQ(accepted->identity.taskId, reference.identity.taskId);
        EXPECT_EQ(accepted->output.field.tlDb, reference.output.field.tlDb);
    }
}
}  // namespace

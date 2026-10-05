#include <algorithm>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "ResultAssembler.h"
#include "TaskPlanner.h"
#include "acoustic/InputContract.h"

namespace {
using namespace dcp::acoustic;
TlRequest Request()
{
    TlRequest request;
    request.frequencyHz = 500.0;
    request.longitudeDeg = 150.0;
    request.latitudeDeg = 30.0;
    request.bearingsDeg = {90.0, 0.0, 90.0};
    request.sourceDepthM = 100.0;
    request.transmitDepthM = 100.0;
    request.receiveDepthM = 150.0;
    request.maxRangeM = 5000.0;
    request.rangeStepM = 500.0;
    request.depthStepM = 100.0;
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
    result.frequencyHz = 500.0;
    result.sourceDepthM = role == SourceRole::kReceive ? 150.0 : 100.0;
    result.field.rangeM = {0.0, 1000.0};
    result.field.depthM = {0.0, 100.0};
    result.field.tlDb = {value, value + 1, value + 2, value + 3};
    result.field.minTlDb = value;
    result.field.displayMinTlDb = value + 0.5;
    return result;
}
TaskPlan Plan(CalculationMode mode = CalculationMode::kSingle, std::size_t sections = 3)
{
    auto request = Request();
    request.mode = mode;
    request.bearingsDeg.resize(sections);
    return std::get<TaskPlan>(PlanTasks(request));
}
// 模拟正式接收入口；任务索引来自固定计划，网络到达顺序不改变槽位顺序。
std::vector<std::optional<SectionResultMessage>> ReceiveSlots(
    std::vector<SectionResultMessage> results, const TaskPlan& plan
)
{
    std::vector<std::optional<SectionResultMessage>> slots(plan.TaskCount());
    for (auto& result : results) {
        const auto source = std::find_if(plan.sources.begin(), plan.sources.end(), [&](const auto& planned) {
            return planned.sourceRole == result.identity.sourceRole;
        });
        EXPECT_NE(source, plan.sources.end());
        if (source == plan.sources.end()) {
            return slots;
        }
        const auto reference = Result(result.identity.sectionIndex, source->sourceRole, 0.0);
        const ExpectedSection expected{
            reference.identity.calculationId,
            reference.identity.taskId,
            reference.identity.sectionIndex,
            reference.identity.sourceRole,
            reference.identity.bearingDeg,
            reference.frequencyHz,
            source->sourceDepthM,
            {result.field.rangeM.front(), result.field.rangeM.back(), result.field.rangeM.size(),
             result.field.depthM.front(), result.field.depthM.back(), result.field.depthM.size()},
            result.field.effectiveParameters,
            result.preparation.provenance,
            result.preparation.preparationRule,
            result.preparation.warnings
        };
        const auto index =
            expected.sectionIndex * plan.sources.size() + static_cast<std::size_t>(source - plan.sources.begin());
        EXPECT_FALSE(AcceptSectionResult(std::move(result), expected, slots.at(index)));
    }
    return slots;
}

TEST(AcousticSdkCoreTest, PlannerPreservesInputOrderAndUsesTwoIndependentRolesForActAndMix)
{
    auto request = Request();
    const auto single = PlanTasks(request);
    ASSERT_TRUE(std::holds_alternative<TaskPlan>(single));
    const auto& singlePlan = std::get<TaskPlan>(single);
    EXPECT_EQ(singlePlan.sectionCount, 3U);
    EXPECT_EQ(singlePlan.TaskCount(), 3U);
    ASSERT_EQ(singlePlan.sources.size(), 1U);
    EXPECT_EQ(singlePlan.sources.front().sourceRole, SourceRole::kSingle);
    EXPECT_EQ(singlePlan.sources.front().sourceDepthM, 100.0);
    EXPECT_FALSE(singlePlan.applyObservation);
    for (auto mode : {CalculationMode::kAct, CalculationMode::kMix}) {
        request.mode = mode;
        const auto output = PlanTasks(request);
        ASSERT_TRUE(std::holds_alternative<TaskPlan>(output));
        const auto& plan = std::get<TaskPlan>(output);
        EXPECT_EQ(plan.sectionCount, 3U);
        EXPECT_EQ(plan.TaskCount(), 6U);
        ASSERT_EQ(plan.sources.size(), 2U);
        EXPECT_EQ(plan.sources[0].sourceRole, SourceRole::kTransmit);
        EXPECT_EQ(plan.sources[0].sourceDepthM, 100.0);
        EXPECT_EQ(plan.sources[1].sourceRole, SourceRole::kReceive);
        EXPECT_EQ(plan.sources[1].sourceDepthM, 150.0);
        EXPECT_TRUE(plan.applyObservation);
    }
}
TEST(AcousticSdkCoreTest, PlannerValidatesOnlySelectedRoleDepthsAndRejectsUnknownModes)
{
    auto request = Request();
    request.transmitDepthM = std::numeric_limits<double>::quiet_NaN();
    request.receiveDepthM = -1.0;
    EXPECT_TRUE(std::holds_alternative<TaskPlan>(PlanTasks(request)));
    request.mode = CalculationMode::kAct;
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request)));
    request.transmitDepthM = 100.0;
    request.receiveDepthM = 150.0;
    request.sourceDepthM = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<TaskPlan>(PlanTasks(request)));
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    request.mode = static_cast<CalculationMode>(99);
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request)));
}
TEST(AcousticSdkCoreTest, PlannerRejectsUnsupportedBeamAndExcessiveFinalBufferBeforeDispatch)
{
    auto request = Request();
    request.solver.beamType = BeamType::kCervenyRayCentered;
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request)));
    request.solver.beamType = BeamType::kGeometricCartesian;
    EXPECT_TRUE(CheckResultBudget(request, std::get<TaskPlan>(PlanTasks(request)), 6600.0, 1));
    request.rangeStepM = 0.0001;
    EXPECT_TRUE(CheckResultBudget(request, std::get<TaskPlan>(PlanTasks(request)), 6600.0, 1024 * 1024 * 1024));
    request = Request();
    request.bearingsDeg.resize(65);
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request)));
}
TEST(AcousticSdkCoreTest, PlannerReservesDecodeCopiesAlongsideRetainedResults)
{
    auto request = Request();
    request.bearingsDeg.resize(1);
    request.maxRangeM = 1023.0;
    request.rangeStepM = 1.0;
    request.depthStepM = 1.0;
    const auto single = std::get<TaskPlan>(PlanTasks(request));
    const std::size_t oneResultBytes = 8 * (1024 * 1024 + 1024 + 1024) + 32768;
    EXPECT_TRUE(CheckResultBudget(request, single, 1023.0, oneResultBytes));
    EXPECT_TRUE(CheckResultBudget(request, single, 1023.0, 5 * oneResultBytes - 1));
    EXPECT_FALSE(CheckResultBudget(request, single, 1023.0, 5 * oneResultBytes));
    request.mode = CalculationMode::kAct;
    const auto pair = std::get<TaskPlan>(PlanTasks(request));
    EXPECT_TRUE(CheckResultBudget(request, pair, 1023.0, 6 * oneResultBytes - 1));
    EXPECT_FALSE(CheckResultBudget(request, pair, 1023.0, 6 * oneResultBytes));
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
        "calculation", CalculationMode::kAct, {}, ReceiveSlots(std::move(results), Plan(CalculationMode::kAct)),
        Plan(CalculationMode::kAct)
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
    transmit.preparation.warnings = {"声速尾部已填补"};
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    receive.preparation.warnings = transmit.preparation.warnings;
    const auto output = AssembleResults(
        "calculation", CalculationMode::kAct, {}, ReceiveSlots({transmit, receive}, Plan(CalculationMode::kAct, 1)),
        Plan(CalculationMode::kAct, 1)
    );
    ASSERT_TRUE(std::holds_alternative<TlResult>(output));
    EXPECT_EQ(std::get<TlResult>(output).sections.front().warnings, transmit.preparation.warnings);
    receive.preparation.warnings.clear();
    EXPECT_TRUE(std::holds_alternative<CalculationError>(AssembleResults(
        "calculation", CalculationMode::kAct, {}, ReceiveSlots({transmit, receive}, Plan(CalculationMode::kAct, 1)),
        Plan(CalculationMode::kAct, 1)
    )));
}
TEST(AcousticSdkCoreTest, AssemblerRejectsMissingSlotsAndPairCoordinates)
{
    const auto plan = Plan(CalculationMode::kMix, 1);
    auto slots = ReceiveSlots({Result(0, SourceRole::kTransmit, 10.0)}, plan);
    EXPECT_TRUE(std::holds_alternative<CalculationError>(
        AssembleResults("calculation", CalculationMode::kMix, {}, std::move(slots), plan)
    ));
    EXPECT_TRUE(
        std::holds_alternative<CalculationError>(AssembleResults("calculation", CalculationMode::kMix, {}, {}, plan))
    );
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    // 双方各自符合已固定的请求网格，但实际坐标不同，不能逐点配对。
    receive.field.rangeM.back() += 1e-12;
    slots = ReceiveSlots({Result(0, SourceRole::kTransmit, 10.0), receive}, plan);
    ASSERT_TRUE(slots[0]);
    ASSERT_TRUE(slots[1]);
    EXPECT_TRUE(std::holds_alternative<CalculationError>(
        AssembleResults("calculation", CalculationMode::kMix, {}, std::move(slots), plan)
    ));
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
    const auto* payload = accepted->field.tlDb.data();
    auto output = AssembleResults("calculation", CalculationMode::kSingle, {}, std::move(slots), plan);
    ASSERT_TRUE(std::holds_alternative<TlResult>(output));
    EXPECT_EQ(std::get<TlResult>(output).sections.front().tlDb.data(), payload);
}

TEST(AcousticSdkCoreTest, RejectsTamperedIdentitySourceParametersAxesAndPreparation)
{
    auto reference = Result(0, SourceRole::kSingle, 10.0);
    reference.preparation.provenance = {{"dataset", "sound_speed", "digest", 0, false}};
    reference.preparation.warnings = {"准备告警"};
    const ReceiverGrid grid{0.0, 1000.0, 2, 0.0, 100.0, 2};
    reference.field.effectiveParameters.stepM = 10.0;
    const ExpectedSection expected{
        reference.identity.calculationId,
        reference.identity.taskId,
        reference.identity.sectionIndex,
        reference.identity.sourceRole,
        reference.identity.bearingDeg,
        reference.frequencyHz,
        reference.sourceDepthM,
        grid,
        reference.field.effectiveParameters,
        reference.preparation.provenance,
        reference.preparation.preparationRule,
        reference.preparation.warnings
    };
    std::optional<SectionResultMessage> accepted;
    ASSERT_FALSE(AcceptSectionResult(reference, expected, accepted));
    if (!accepted.has_value()) {
        FAIL() << "成功回执未进入会话槽位";
        return;
    }
    EXPECT_EQ(accepted->field.tlDb, reference.field.tlDb);
    const std::vector<std::function<void(SectionResultMessage&)>> corruptions{
        [](auto& value) { value.identity.calculationId += "changed"; },
        [](auto& value) { value.identity.taskId += "changed"; },
        [](auto& value) { ++value.identity.sectionIndex; },
        [](auto& value) { value.identity.sourceRole = SourceRole::kReceive; },
        [](auto& value) { value.identity.bearingDeg += 1.0; },
        [](auto& value) { value.frequencyHz += 1.0; },
        [](auto& value) { value.sourceDepthM += 1.0; },
        [](auto& value) { value.field.rangeM.back() += 1.0; },
        [](auto& value) { value.field.depthM.back() += 1.0; },
        [](auto& value) { value.field.effectiveParameters.stepM += 1.0; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.phaseSign = 1; },
        [](auto& value) { value.preparation.provenance.front().fingerprint += "changed"; },
        [](auto& value) { value.preparation.preparationRule += "changed"; },
        [](auto& value) { value.preparation.warnings.clear(); }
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
        EXPECT_EQ(accepted->field.tlDb, reference.field.tlDb);
    }
}
}  // namespace

#include <algorithm>
#include <functional>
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
TEST(AcousticSdkCoreTest, PlannerPreservesInputOrderAndUsesTwoIndependentRolesForActAndMix)
{
    auto request = Request();
    ASSERT_FALSE(ValidateRequest(request));
    const auto single = PlanTasks(request, 6600.0, 8 * 1024 * 1024);
    ASSERT_TRUE(std::holds_alternative<std::vector<PlannedTask>>(single));
    EXPECT_EQ(std::get<std::vector<PlannedTask>>(single).size(), 3U);
    for (auto mode : {CalculationMode::kAct, CalculationMode::kMix}) {
        request.mode = mode;
        const auto output = PlanTasks(request, 6600.0, 8 * 1024 * 1024);
        ASSERT_TRUE(std::holds_alternative<std::vector<PlannedTask>>(output));
        const auto& tasks = std::get<std::vector<PlannedTask>>(output);
        ASSERT_EQ(tasks.size(), 6U);
        for (std::size_t index = 0; index < 3; ++index) {
            EXPECT_EQ(tasks[index * 2].sectionIndex, index);
            EXPECT_EQ(tasks[index * 2 + 1].sectionIndex, index);
            EXPECT_EQ(tasks[index * 2].sourceRole, SourceRole::kTransmit);
            EXPECT_EQ(tasks[index * 2 + 1].sourceRole, SourceRole::kReceive);
            EXPECT_EQ(tasks[index * 2 + 1].sourceDepthM, 150.0);
        }
    }
}
TEST(AcousticSdkCoreTest, PlannerRejectsUnsupportedBeamAndExcessiveFinalBufferBeforeDispatch)
{
    auto request = Request();
    request.solver.beamType = BeamType::kCervenyRayCentered;
    ASSERT_TRUE(ValidateRequest(request));
    request.solver.beamType = BeamType::kGeometricCartesian;
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request, 6600.0, 1)));
    request.rangeStepM = 0.0001;
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request, 6600.0, 1024 * 1024 * 1024)));
    request = Request();
    request.bearingsDeg.resize(65);
    EXPECT_TRUE(ValidateRequest(request));
}
TEST(AcousticSdkCoreTest, PlannerReservesDecodeCopiesAlongsideRetainedResults)
{
    auto request = Request();
    request.bearingsDeg.resize(1);
    request.maxRangeM = 1023.0;
    request.rangeStepM = 1.0;
    request.depthStepM = 1.0;
    const std::size_t oneResultBytes = 8 * (1024 * 1024 + 1024 + 1024) + 32768;
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request, 1023.0, oneResultBytes)));
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request, 1023.0, 5 * oneResultBytes - 1)));
    EXPECT_TRUE(std::holds_alternative<std::vector<PlannedTask>>(PlanTasks(request, 1023.0, 5 * oneResultBytes)));
    request.mode = CalculationMode::kAct;
    EXPECT_TRUE(std::holds_alternative<CalculationError>(PlanTasks(request, 1023.0, 6 * oneResultBytes - 1)));
    EXPECT_TRUE(std::holds_alternative<std::vector<PlannedTask>>(PlanTasks(request, 1023.0, 6 * oneResultBytes)));
}
TEST(AcousticSdkCoreTest, OutOfOrderPairingPreservesRepeatedBearingsAndOriginalDbAverage)
{
    std::vector<SectionResultMessage> results;
    for (std::size_t section = 0; section < 3; ++section) {
        results.push_back(Result(section, SourceRole::kTransmit, 10.0 + static_cast<double>(section)));
        results.push_back(Result(section, SourceRole::kReceive, 20.0 + static_cast<double>(section)));
    }
    std::reverse(results.begin(), results.end());
    const auto output = AssembleResults("calculation", CalculationMode::kAct, {}, std::move(results), 3);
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
    const auto output = AssembleResults("calculation", CalculationMode::kAct, {}, {transmit, receive}, 1);
    ASSERT_TRUE(std::holds_alternative<TlResult>(output));
    EXPECT_EQ(std::get<TlResult>(output).sections.front().warnings, transmit.preparation.warnings);
    receive.preparation.warnings.clear();
    EXPECT_TRUE(std::holds_alternative<CalculationError>(
        AssembleResults("calculation", CalculationMode::kAct, {}, {transmit, receive}, 1)
    ));
}
TEST(AcousticSdkCoreTest, AssemblerRejectsDuplicateMissingAndMismatchedActualGrids)
{
    const auto reject = [](std::vector<SectionResultMessage> results) {
        return std::holds_alternative<CalculationError>(
            AssembleResults("calculation", CalculationMode::kMix, {}, std::move(results), 1)
        );
    };
    EXPECT_TRUE(reject({Result(0, SourceRole::kTransmit, 10.0)}));
    EXPECT_TRUE(reject({Result(0, SourceRole::kTransmit, 10.0), Result(0, SourceRole::kTransmit, 20.0)}));
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    receive.field.rangeM.back() = 1001.0;
    EXPECT_TRUE(reject({Result(0, SourceRole::kTransmit, 10.0), receive}));
    receive.field.tlDb.clear();
    EXPECT_TRUE(reject({Result(0, SourceRole::kTransmit, 10.0), receive}));
}
TEST(AcousticSdkCoreTest, RejectsTamperedIdentitySourceParametersAxesAndPreparation)
{
    auto reference = Result(0, SourceRole::kSingle, 10.0);
    reference.preparation.provenance = {{"dataset", "sound_speed", "digest", 0, false}};
    reference.preparation.warnings = {"准备告警"};
    const ReceiverGrid grid{0.0, 1000.0, 2, 0.0, 100.0, 2};
    reference.field.effectiveParameters = InputContract::EffectiveParameters({}, grid, false);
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
    ASSERT_FALSE(ValidateSectionResult(reference, expected));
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
    for (const auto& corrupt : corruptions) {
        auto value = reference;
        corrupt(value);
        EXPECT_TRUE(ValidateSectionResult(value, expected));
    }
}
}  // namespace

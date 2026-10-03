#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "ResultAssembler.h"
#include "TaskPlanner.h"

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
SectionResult Result(std::size_t section, SourceRole role, double value)
{
    SectionResult result;
    result.calculationId = "calculation";
    result.taskId = "task-" + std::to_string(section) + "-" + std::to_string(static_cast<int>(role));
    result.sectionIndex = section;
    result.sourceRole = role;
    result.bearingDeg = section == 1 ? 0.0 : 90.0;
    result.frequencyHz = 500.0;
    result.sourceDepthM = role == SourceRole::kReceive ? 150.0 : 100.0;
    result.rangeM = {0.0, 1000.0};
    result.depthM = {0.0, 100.0};
    result.tlDb = {value, value + 1, value + 2, value + 3};
    result.minTlDb = value;
    result.displayMinTlDb = value + 0.5;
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
    std::vector<SectionResult> results;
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
    transmit.warnings = {"声速尾部已填补"};
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    receive.warnings = transmit.warnings;
    const auto output = AssembleResults("calculation", CalculationMode::kAct, {}, {transmit, receive}, 1);
    ASSERT_TRUE(std::holds_alternative<TlResult>(output));
    EXPECT_EQ(std::get<TlResult>(output).sections.front().warnings, transmit.warnings);
    receive.warnings.clear();
    EXPECT_TRUE(std::holds_alternative<CalculationError>(
        AssembleResults("calculation", CalculationMode::kAct, {}, {transmit, receive}, 1)
    ));
}
TEST(AcousticSdkCoreTest, AssemblerRejectsDuplicateMissingAndMismatchedActualGrids)
{
    const auto reject = [](std::vector<SectionResult> results) {
        return std::holds_alternative<CalculationError>(
            AssembleResults("calculation", CalculationMode::kMix, {}, std::move(results), 1)
        );
    };
    EXPECT_TRUE(reject({Result(0, SourceRole::kTransmit, 10.0)}));
    EXPECT_TRUE(reject({Result(0, SourceRole::kTransmit, 10.0), Result(0, SourceRole::kTransmit, 20.0)}));
    auto receive = Result(0, SourceRole::kReceive, 20.0);
    receive.rangeM.back() = 1001.0;
    EXPECT_TRUE(reject({Result(0, SourceRole::kTransmit, 10.0), receive}));
    receive.tlDb.clear();
    EXPECT_TRUE(reject({Result(0, SourceRole::kTransmit, 10.0), receive}));
}
}  // namespace

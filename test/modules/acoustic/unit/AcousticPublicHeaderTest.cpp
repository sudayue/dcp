#include <algorithm>
#include <cmath>
#include <utility>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"
#include "acoustic/AcousticResultTypes.h"

namespace dcp::acoustic {
namespace {
TEST(AcousticPublicHeaderTest, BusinessResultValuesKeepZeroPresenceAndLocalFieldSummaryWithoutExecution)
{
    SectionKey missing;
    SectionKey zero{0, 0, SourceRole::kSingle};
    EXPECT_NE(missing, zero);
    const FieldStatistics zeroStatistics{0.0, 0.0};
    ASSERT_TRUE(zeroStatistics.minimum);
    ASSERT_TRUE(zeroStatistics.displayThreshold);
    EXPECT_DOUBLE_EQ(*zeroStatistics.minimum, 0.0);
    EXPECT_DOUBLE_EQ(*zeroStatistics.displayThreshold, 0.0);
    EXPECT_TRUE(zero.caseIndex.has_value());
    EXPECT_EQ(*zero.caseIndex, 0U);
    EXPECT_TRUE(zero.directionIndex.has_value());
    CaseResult item;
    item.index = 0;
    item.parameters.position.longitude = 0.0;
    item.parameters.position.latitude = 0.0;
    item.parameters.frequency = 1000.0;
    item.parameters.sonarDepth = 30.0;
    item.parameters.targetDepth = 2000.0;
    item.parameters.calType = 0;
    item.parameters.acType = 0;
    item.outcome = CaseOutcome::kCalculated;
    DirectionResult direction;
    direction.index = 0;
    SoundField data;
    data.grid.ranges = {0.0};
    for (std::size_t index = 0; index < 70; ++index) {
        data.grid.depths.push_back(10.0 * index);
    }
    data.loss.assign(70, 160.0);
    direction.field.data = std::move(data);
    direction.field.statistics = {160.0, 160.0};
    direction.sources.push_back(
        {SourceRole::kSingle,
         {1000.0, 2000.0, std::nullopt},
         std::nullopt,
         {0.0, 0.0, 1, 0.0, 690.0, 70},
         {160.0, 160.0}}
    );
    EXPECT_FALSE(direction.sources.front().effectiveSolver);
    item.directions.push_back(std::move(direction));
    CalculationResult result{"actual-root", {}, {}};
    result.cases.push_back(std::move(item));
    EXPECT_TRUE(result.executions.empty());
    ASSERT_EQ(result.cases.size(), 1U);
    const auto& actualCase = result.cases.front();
    const auto& parameters = actualCase.parameters;
    if (!parameters.position.longitude || !parameters.position.latitude || !parameters.calType || !parameters.acType) {
        FAIL() << "已交付参数的显式零值presence丢失";
        return;
    }
    EXPECT_DOUBLE_EQ(*parameters.position.longitude, 0.0);
    EXPECT_DOUBLE_EQ(*parameters.position.latitude, 0.0);
    EXPECT_EQ(*parameters.calType, 0);
    EXPECT_EQ(*parameters.acType, 0);
    ASSERT_EQ(actualCase.directions.size(), 1U);
    const auto& statistics = actualCase.directions.front().field.statistics;
    if (!statistics.minimum) {
        FAIL() << "已交付矩阵的minimum缺失";
        return;
    }
    EXPECT_DOUBLE_EQ(*statistics.minimum, 160.0);
}
TEST(AcousticPublicHeaderTest, OwnedPhysicalValuesAndSolverUseOnlyPublicApi)
{
    SectionInput input;
    input.frequency = 1000.0;
    input.sourceDepth = 100.0;
    input.grid.startRange = 0.0;
    input.grid.endRange = 1000.0;
    input.grid.rangeCount = 5;
    input.grid.startDepth = 0.0;
    input.grid.endDepth = 900.0;
    input.grid.depthCount = 10;
    input.solver.settings.boxRange = 1100.0;
    input.solver.settings.boxDepth = 1200.0;
    input.medium.soundSpeed.depth = {0.0, 2000.0};
    input.medium.soundSpeed.speed = {1500.0, 1500.0};
    input.medium.bathymetry.waterDepth = {1000.0};
    BottomMaterial material;
    material.compressionalSpeed = 1600.0;
    material.compressionalAttenuation = 0.5;
    material.density = 1.8;
    input.medium.bottomMaterials.push_back(material);

    const auto* ownedStorage = input.medium.soundSpeed.speed.data();
    auto consumed = std::move(input);
    EXPECT_EQ(consumed.medium.soundSpeed.speed.data(), ownedStorage);
    auto contract = InputContract::Check(consumed);
    ASSERT_TRUE(std::holds_alternative<InputContract>(contract));
    EXPECT_EQ(std::get<InputContract>(contract).step, 90.0);

    auto solved = TlSolver::Solve(std::move(consumed));
    ASSERT_TRUE(std::holds_alternative<SectionField>(solved));
    const auto& field = std::get<SectionField>(solved);
    EXPECT_EQ(field.tl.size(), 50U);
    EXPECT_TRUE(InputContract::MatchesAxis(field.range, 0.0, 1000.0, 5));
    EXPECT_TRUE(InputContract::MatchesAxis(field.depth, 0.0, 900.0, 10));
    EXPECT_TRUE(std::all_of(field.tl.begin(), field.tl.end(), [](double value) { return std::isfinite(value); }));
}
}  // namespace
}  // namespace dcp::acoustic

#include <limits>
#include <variant>

#include <gtest/gtest.h>

#include "acoustic/CalculationPlan.h"

namespace {
using namespace dcp::acoustic;
CalculationParameters Parameters()
{
    CalculationParameters parameters;
    parameters.frequencyHz = 500.0;
    parameters.bearingsDeg = {90.0, 0.0, 90.0};
    parameters.sources = SingleSource{100.0};
    parameters.maxRangeM = 5000.0;
    parameters.rangeStepM = 500.0;
    parameters.depthStepM = 100.0;
    return parameters;
}
TEST(AcousticCalculationPlanTest, VariantOwnsModeAndPreservesOrderAndRoles)
{
    auto parameters = Parameters();
    const auto single = std::get<CalculationPlan>(PlanCalculation(parameters));
    EXPECT_EQ(single.Parameters().bearingsDeg, parameters.bearingsDeg);
    EXPECT_EQ(single.Mode(), CalculationMode::kSingle);
    EXPECT_EQ(single.TaskCount(), 3U);
    EXPECT_FALSE(single.ApplyObservation());
    parameters.sources = ActSources{100.0, 150.0};
    const auto act = std::get<CalculationPlan>(PlanCalculation(parameters));
    parameters.sources = MixSources{100.0, 150.0};
    const auto mix = std::get<CalculationPlan>(PlanCalculation(parameters));
    EXPECT_EQ(act.Mode(), CalculationMode::kAct);
    EXPECT_EQ(mix.Mode(), CalculationMode::kMix);
    for (const auto& plan : {act, mix}) {
        EXPECT_EQ(plan.TaskCount(), 6U);
        ASSERT_EQ(plan.Sources().size(), 2U);
        EXPECT_EQ(plan.Sources()[0].sourceRole, SourceRole::kTransmit);
        EXPECT_EQ(plan.Sources()[0].sourceDepthM, 100.0);
        EXPECT_EQ(plan.Sources()[1].sourceRole, SourceRole::kReceive);
        EXPECT_EQ(plan.Sources()[1].sourceDepthM, 150.0);
        EXPECT_TRUE(plan.ApplyObservation());
    }
}
TEST(AcousticCalculationPlanTest, RejectsInvalidDepthsBearingsAndUnsupportedOptions)
{
    auto parameters = Parameters();
    for (double depth : {0.0, -1.0, 100001.0, std::numeric_limits<double>::quiet_NaN()}) {
        parameters.sources = SingleSource{depth};
        EXPECT_TRUE(std::holds_alternative<InputFailure>(PlanCalculation(parameters)));
        parameters.sources = ActSources{100.0, depth};
        EXPECT_TRUE(std::holds_alternative<InputFailure>(PlanCalculation(parameters)));
        parameters.sources = MixSources{depth, 150.0};
        EXPECT_TRUE(std::holds_alternative<InputFailure>(PlanCalculation(parameters)));
    }
    parameters = Parameters();
    parameters.bearingsDeg.resize(64);
    EXPECT_TRUE(std::holds_alternative<CalculationPlan>(PlanCalculation(parameters)));
    parameters.bearingsDeg.resize(65);
    EXPECT_TRUE(std::holds_alternative<InputFailure>(PlanCalculation(parameters)));
    parameters = Parameters();
    parameters.solver.beamType = BeamType::kCervenyRayCentered;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(PlanCalculation(parameters)));
}
}  // namespace

#include <limits>
#include <variant>

#include <gtest/gtest.h>

#include "calculation/CalculationPlan.h"

namespace {
using namespace dcp::acoustic;
using namespace dcp::acoustic_plugin;
CalculationParameters Parameters()
{
    CalculationParameters parameters;
    parameters.frequency = 500.0;
    parameters.bearings = {90.0, 0.0, 90.0};
    parameters.sources = SingleSource{100.0};
    parameters.maxRange = 5000.0;
    parameters.rangeStep = 500.0;
    parameters.depthStep = 100.0;
    return parameters;
}
TEST(AcousticCalculationPlanTest, VariantOwnsModeAndPreservesOrderAndRoles)
{
    auto parameters = Parameters();
    const auto single = std::get<CalculationPlan>(PlanCalculation(parameters));
    EXPECT_EQ(single.Parameters().bearings, parameters.bearings);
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
        EXPECT_EQ(plan.Sources()[0].sourceDepth, 100.0);
        EXPECT_EQ(plan.Sources()[1].sourceRole, SourceRole::kReceive);
        EXPECT_EQ(plan.Sources()[1].sourceDepth, 150.0);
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
    parameters.bearings.resize(64);
    EXPECT_TRUE(std::holds_alternative<CalculationPlan>(PlanCalculation(parameters)));
    parameters.bearings.resize(65);
    EXPECT_TRUE(std::holds_alternative<InputFailure>(PlanCalculation(parameters)));
    parameters = Parameters();
    parameters.solver.settings.beamType = BeamType::kCervenyRayCentered;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(PlanCalculation(parameters)));
}
}  // namespace

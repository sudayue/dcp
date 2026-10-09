#include <cmath>
#include <functional>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "acoustic/FieldComposition.h"

namespace {
using namespace dcp::acoustic;
SectionOutput Output(double sourceDepthM = 100.0, double value = 10.0)
{
    SectionOutput output;
    output.frequencyHz = 500.0;
    output.sourceDepthM = sourceDepthM;
    output.field.rangeM = {0.0, 1000.0};
    output.field.depthM = {0.0, 100.0};
    output.field.tlDb = {value, value + 1.0, value + 2.0, value + 3.0};
    output.field.minTlDb = value;
    output.field.displayMinTlDb = value + 0.5;
    output.preparation.provenance = {
        {"sound", "speed", "digest", 7, true}, {"bottom", "elevation", "digest2", 0, false}
    };
    output.preparation.warnings = {"准备告警"};
    return output;
}
TEST(AcousticFieldCompositionTest, SingleMovesArraysAndPairReusesTransmitStorage)
{
    auto single = Output();
    const auto* payload = single.field.tlDb.data();
    const auto* range = single.field.rangeM.data();
    const auto section = ComposeSection(90.0, std::move(single));
    EXPECT_EQ(section.tlDb.data(), payload);
    EXPECT_EQ(section.rangeM.data(), range);
    auto transmit = Output();
    transmit.field.effectiveParameters.stepM = 10.0;
    auto receive = Output(150.0, 20.0);
    receive.field.effectiveParameters.stepM = 15.0;
    payload = transmit.field.tlDb.data();
    auto composed = ComposeSection(90.0, std::move(transmit), std::move(receive));
    ASSERT_TRUE(std::holds_alternative<TlSection>(composed));
    const auto& pair = std::get<TlSection>(composed);
    EXPECT_EQ(pair.tlDb.data(), payload);
    EXPECT_EQ(pair.tlDb, (std::vector<double>{15.0, 16.0, 17.0, 18.0}));
    EXPECT_EQ(pair.minTlDb, 15.0);
    EXPECT_EQ(pair.displayMinTlDb, 15.5);
    EXPECT_EQ(pair.sourceDepthsM, (std::vector<double>{100.0, 150.0}));
    ASSERT_EQ(pair.effectiveParameters.size(), 2U);
    EXPECT_EQ(pair.effectiveParameters[0].stepM, 10.0);
    EXPECT_EQ(pair.effectiveParameters[1].stepM, 15.0);
}
TEST(AcousticFieldCompositionTest, StrictContractRejectsEveryParameterAndPreparationChange)
{
    const auto output = Output();
    const SectionResultContract expected{
        500.0, 100.0, {0.0, 1000.0, 2, 0.0, 100.0, 2}, output.field.effectiveParameters, output.preparation
    };
    ASSERT_FALSE(CheckSectionResult(output, expected));
    const std::vector<std::function<void(SectionOutput&)>> corruptions{
        [](auto& value) { value.frequencyHz += 1.0; },
        [](auto& value) { value.sourceDepthM += 1.0; },
        [](auto& value) { value.field.tlDb.clear(); },
        [](auto& value) { value.field.rangeM.back() += 1e-10; },
        [](auto& value) { value.field.depthM.back() += 1e-10; },
        [](auto& value) { value.field.effectiveParameters.fieldMode = FieldMode::kCoherent; },
        [](auto& value) { value.field.effectiveParameters.beamType = BeamType::kCervenyRayCentered; },
        [](auto& value) { value.field.effectiveParameters.beamWidth = BeamWidth::kSpaceFilling; },
        [](auto& value) { value.field.effectiveParameters.beamCurvature = BeamCurvature::kDouble; },
        [](auto& value) { value.field.effectiveParameters.beamShift = !value.field.effectiveParameters.beamShift; },
        [](auto& value) { value.field.effectiveParameters.absorptionModel = AbsorptionModel::kThorp; },
        [](auto& value) { value.field.effectiveParameters.bottomBoundary = BottomBoundary::kRigid; },
        [](auto& value) { value.field.effectiveParameters.surfaceBoundary = SurfaceBoundary::kRigid; },
        [](auto& value) {
            value.field.effectiveParameters.soundSpeedInterpolation = SoundSpeedInterpolation::kQuadratic;
        },
        [](auto& value) { ++value.field.effectiveParameters.rayCount; },
        [](auto& value) { value.field.effectiveParameters.stepM += 1.0; },
        [](auto& value) { value.field.effectiveParameters.minLaunchAngleDeg += 1.0; },
        [](auto& value) { value.field.effectiveParameters.maxLaunchAngleDeg += 1.0; },
        [](auto& value) { value.field.effectiveParameters.boxRangeM += 1.0; },
        [](auto& value) { value.field.effectiveParameters.boxDepthM += 1.0; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.enabled = true; },
        [](auto& value) { ++value.field.effectiveParameters.verticalArray.elementCount; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.elementSpacingM += 1.0; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.elementDepthsM = {100.0}; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.steeringAngleDeg += 1.0; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.normalizePower = false; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.phaseSign = 1; },
        [](auto& value) { value.preparation.provenance.front().datasetId += "changed"; },
        [](auto& value) { value.preparation.provenance.front().quantity += "changed"; },
        [](auto& value) { value.preparation.provenance.front().fingerprint += "changed"; },
        [](auto& value) { ++value.preparation.provenance.front().timeIndex; },
        [](auto& value) { value.preparation.provenance.front().observationsApplied = false; },
        [](auto& value) { std::swap(value.preparation.provenance[0], value.preparation.provenance[1]); },
        [](auto& value) { value.preparation.preparationRule += "changed"; },
        [](auto& value) { value.preparation.warnings.clear(); }
    };
    for (const auto& corrupt : corruptions) {
        auto changed = output;
        corrupt(changed);
        EXPECT_TRUE(CheckSectionResult(changed, expected));
    }
}
TEST(AcousticFieldCompositionTest, PairRejectsDifferentAxesAndPreparationWithoutResampling)
{
    const auto transmit = Output();
    auto receive = Output(150.0, 20.0);
    receive.field.rangeM.back() += 1e-10;
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(ComposeSection(90.0, transmit, receive)));
    receive = Output(150.0, 20.0);
    receive.preparation.warnings.clear();
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(ComposeSection(90.0, transmit, receive)));
    receive = Output(150.0, 20.0);
    std::swap(receive.preparation.provenance[0], receive.preparation.provenance[1]);
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(ComposeSection(90.0, transmit, receive)));
    receive = Output(150.0, 20.0);
    receive.preparation.provenance.pop_back();
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(ComposeSection(90.0, transmit, receive)));
}
TEST(AcousticFieldCompositionTest, FixedParametersUseExactValuesWithoutToleranceOrNormalization)
{
    const auto reference = Output();
    const SectionResultContract expected{
        500.0, 100.0, {0.0, 1000.0, 2, 0.0, 100.0, 2}, reference.field.effectiveParameters, reference.preparation
    };
    auto changed = reference;
    changed.field.effectiveParameters.stepM = -0.0;
    EXPECT_FALSE(CheckSectionResult(changed, expected));
    changed.field.effectiveParameters.verticalArray.elementSpacingM =
        std::nextafter(expected.effectiveParameters.verticalArray.elementSpacingM, 3.0);
    EXPECT_TRUE(CheckSectionResult(changed, expected));
    changed = reference;
    changed.field.effectiveParameters.maxLaunchAngleDeg =
        std::nextafter(expected.effectiveParameters.maxLaunchAngleDeg, 90.0);
    EXPECT_TRUE(CheckSectionResult(changed, expected));
    changed = reference;
    changed.field.effectiveParameters.boxDepthM = std::numeric_limits<double>::quiet_NaN();
    auto invalidExpected = expected;
    invalidExpected.effectiveParameters = changed.field.effectiveParameters;
    EXPECT_TRUE(CheckSectionResult(changed, invalidExpected));
}
}  // namespace

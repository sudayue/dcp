#include <cmath>
#include <functional>
#include <limits>
#include <vector>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"

namespace {
using namespace dcp::acoustic;
SectionOutput Output(double sourceDepthM = 100.0, double value = 10.0)
{
    SectionOutput output;
    output.frequency = 500.0;
    output.sourceDepth = sourceDepthM;
    output.field.range = {0.0, 1000.0};
    output.field.depth = {0.0, 100.0};
    output.field.tl = {value, value + 1.0, value + 2.0, value + 3.0};
    output.field.minTl = value;
    output.field.displayMinTl = value + 0.5;
    output.preparation.provenance = {
        {"sound", "speed", "digest", 7, true}, {"bottom", "elevation", "digest2", 0, false}
    };
    output.preparation.warnings = {"准备告警"};
    return output;
}
TEST(AcousticFieldCompositionTest, SingleMovesArraysAndPairReusesTransmitStorage)
{
    auto single = Output();
    const auto* payload = single.field.tl.data();
    const auto* range = single.field.range.data();
    const auto section = ComposeSection(90.0, std::move(single));
    EXPECT_EQ(section.tl.data(), payload);
    EXPECT_EQ(section.range.data(), range);
    auto transmit = Output();
    transmit.field.effectiveParameters.settings.step = 10.0;
    auto receive = Output(150.0, 20.0);
    receive.field.effectiveParameters.settings.step = 15.0;
    payload = transmit.field.tl.data();
    auto composed = ComposeSection(90.0, std::move(transmit), std::move(receive));
    ASSERT_TRUE(std::holds_alternative<TlSection>(composed));
    const auto& pair = std::get<TlSection>(composed);
    EXPECT_EQ(pair.tl.data(), payload);
    EXPECT_EQ(pair.tl, (std::vector<double>{15.0, 16.0, 17.0, 18.0}));
    EXPECT_EQ(pair.minTl, 15.0);
    EXPECT_EQ(pair.displayMinTl, 15.5);
    EXPECT_EQ(pair.sourceDepths, (std::vector<double>{100.0, 150.0}));
    ASSERT_EQ(pair.effectiveParameters.size(), 2U);
    EXPECT_EQ(pair.effectiveParameters[0].settings.step, 10.0);
    EXPECT_EQ(pair.effectiveParameters[1].settings.step, 15.0);
}
TEST(AcousticFieldCompositionTest, StrictContractRejectsEveryParameterAndPreparationChange)
{
    const auto output = Output();
    const SectionResultContract expected{
        500.0, 100.0, {0.0, 1000.0, 2, 0.0, 100.0, 2}, output.field.effectiveParameters, output.preparation
    };
    ASSERT_FALSE(CheckSectionResult(output, expected));
    const std::vector<std::function<void(SectionOutput&)>> corruptions{
        [](auto& value) { value.frequency += 1.0; },
        [](auto& value) { value.sourceDepth += 1.0; },
        [](auto& value) { value.field.tl.clear(); },
        [](auto& value) { value.field.range.back() += 1e-10; },
        [](auto& value) { value.field.depth.back() += 1e-10; },
        [](auto& value) { value.field.effectiveParameters.settings.fieldMode = FieldMode::kCoherent; },
        [](auto& value) { value.field.effectiveParameters.settings.beamType = BeamType::kCervenyRayCentered; },
        [](auto& value) { value.field.effectiveParameters.settings.beamWidth = BeamWidth::kSpaceFilling; },
        [](auto& value) { value.field.effectiveParameters.settings.beamCurvature = BeamCurvature::kDouble; },
        [](auto& value) {
            value.field.effectiveParameters.settings.beamShift = !value.field.effectiveParameters.settings.beamShift;
        },
        [](auto& value) { value.field.effectiveParameters.absorptionModel = AbsorptionModel::kThorp; },
        [](auto& value) { value.field.effectiveParameters.bottomBoundary = BottomBoundary::kRigid; },
        [](auto& value) { value.field.effectiveParameters.surfaceBoundary = SurfaceBoundary::kRigid; },
        [](auto& value) {
            value.field.effectiveParameters.settings.soundSpeedInterpolation = SoundSpeedInterpolation::kQuadratic;
        },
        [](auto& value) { ++value.field.effectiveParameters.settings.rayCount; },
        [](auto& value) { value.field.effectiveParameters.settings.step += 1.0; },
        [](auto& value) { value.field.effectiveParameters.settings.minLaunchAngle += 1.0; },
        [](auto& value) { value.field.effectiveParameters.settings.maxLaunchAngle += 1.0; },
        [](auto& value) { value.field.effectiveParameters.settings.boxRange += 1.0; },
        [](auto& value) { value.field.effectiveParameters.settings.boxDepth += 1.0; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.enabled = true; },
        [](auto& value) { ++value.field.effectiveParameters.verticalArray.elementCount; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.elementSpacing += 1.0; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.actual.elementDepths = {100.0}; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.actual.steeringAngle += 1.0; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.actual.normalizePower = false; },
        [](auto& value) { value.field.effectiveParameters.verticalArray.actual.phaseSign = 1; },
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
TEST(AcousticFieldCompositionTest, BusinessFieldContractBorrowsOwnedDataAndChecksPresenceSourceSettingsAndGrid)
{
    const auto output = Output();
    const Source source{output.frequency, output.sourceDepth, std::nullopt};
    const FieldResult field{
        SoundField{{output.field.range, output.field.depth}, output.field.tl},
        {output.field.minTl, output.field.displayMinTl}
    };
    const FieldResultContract expected{
        source, {0.0, 1000.0, 2, 0.0, 100.0, 2}, output.field.effectiveParameters.settings, output.preparation
    };
    const auto& settings = output.field.effectiveParameters.settings;
    ASSERT_TRUE(field.data.has_value());
    const auto* storage = field.data->loss.data();
    ASSERT_FALSE(CheckSectionResult(source, settings, field, output.preparation, expected));
    EXPECT_EQ(field.data->loss.data(), storage);
    auto changedSource = source;
    changedSource.depth += 1.0;
    EXPECT_TRUE(CheckSectionResult(changedSource, settings, field, output.preparation, expected));
    changedSource = source;
    changedSource.array = VerticalArray{{source.depth}, 0.0, true, -1};
    EXPECT_TRUE(CheckSectionResult(changedSource, settings, field, output.preparation, expected));
    auto changedSettings = settings;
    changedSettings.step += 1.0;
    EXPECT_TRUE(CheckSectionResult(source, changedSettings, field, output.preparation, expected));
    auto changedField = field;
    ASSERT_TRUE(changedField.data.has_value());
    ASSERT_FALSE(changedField.data->grid.depths.empty());
    changedField.data.value().grid.depths.back() += 1e-10;
    EXPECT_TRUE(CheckSectionResult(source, settings, changedField, output.preparation, expected));
    changedField = field;
    changedField.statistics.minimum.reset();
    EXPECT_TRUE(CheckSectionResult(source, settings, changedField, output.preparation, expected));
    changedField = field;
    changedField.statistics.displayThreshold.reset();
    EXPECT_TRUE(CheckSectionResult(source, settings, changedField, output.preparation, expected));
    changedField = field;
    changedField.data.reset();
    EXPECT_TRUE(CheckSectionResult(source, settings, changedField, output.preparation, expected));
    auto changedPreparation = output.preparation;
    changedPreparation.warnings.clear();
    EXPECT_TRUE(CheckSectionResult(source, settings, field, changedPreparation, expected));
    auto invalidExpected = expected;
    invalidExpected.grid.rangeCount = std::numeric_limits<std::size_t>::max();
    EXPECT_TRUE(CheckSectionResult(source, settings, field, output.preparation, invalidExpected));
    EXPECT_EQ(field.data->loss.data(), storage);
}
TEST(AcousticFieldCompositionTest, PairRejectsDifferentAxesAndPreparationWithoutResampling)
{
    const auto transmit = Output();
    auto receive = Output(150.0, 20.0);
    receive.field.range.back() += 1e-10;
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
    changed.field.effectiveParameters.settings.step = -0.0;
    EXPECT_FALSE(CheckSectionResult(changed, expected));
    changed.field.effectiveParameters.verticalArray.elementSpacing =
        std::nextafter(expected.effectiveParameters.verticalArray.elementSpacing, 3.0);
    EXPECT_TRUE(CheckSectionResult(changed, expected));
    changed = reference;
    changed.field.effectiveParameters.settings.maxLaunchAngle =
        std::nextafter(expected.effectiveParameters.settings.maxLaunchAngle, 90.0);
    EXPECT_TRUE(CheckSectionResult(changed, expected));
    changed = reference;
    changed.field.effectiveParameters.settings.boxDepth = std::numeric_limits<double>::quiet_NaN();
    auto invalidExpected = expected;
    invalidExpected.effectiveParameters = changed.field.effectiveParameters;
    EXPECT_TRUE(CheckSectionResult(changed, invalidExpected));
}
}  // namespace

#include <limits>
#include <utility>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"
#include "environment/Environment.h"

namespace dcp::acoustic {
namespace {
environment::SoundSpeedSection Sound()
{
    return {{0.0, 2000.0}, {0.0, 1000.0}, {1500.0, 1501.0, 1502.0, 1503.0}};
}

SectionPreparationParameters Parameters()
{
    SectionPreparationParameters parameters;
    parameters.frequency = 1000.0;
    parameters.sourceDepths = {50.0, 30.0};
    parameters.maxRange = 1000.0;
    parameters.rangeStep = 50.0;
    parameters.depthStep = 10.0;
    parameters.bottomRange = {0.0, 2000.0};
    parameters.bottomMaterials = {{1600.0, 0.5, 0.0, 0.0, 1.8}, {1601.0, 0.6, 0.0, 0.0, 1.9}};
    return parameters;
}

TEST(TypedEnvironmentPreparationTest, PositiveDepthMovesSameBuffersAndMatchesElevationCore)
{
    environment::BathymetrySection native{{0.0, 2000.0}, {300.0, 310.0}};
    const auto* rangeStorage = native.range.data();
    const auto* depthStorage = native.waterDepth.data();
    auto prepared = PrepareSection(Sound(), std::move(native), Parameters(), {});
    auto reference =
        PrepareSection(Sound(), environment::ElevationSection{{0.0, 2000.0}, {-300.0, -310.0}}, Parameters(), {});
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(prepared));
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(reference));
    const auto& actual = std::get<PreparedSection>(prepared);
    const auto& expected = std::get<PreparedSection>(reference);
    EXPECT_EQ(actual.input.medium.bathymetry.range.data(), rangeStorage);
    EXPECT_EQ(actual.input.medium.bathymetry.waterDepth.data(), depthStorage);
    EXPECT_EQ(actual.input.medium.bathymetry.range, expected.input.medium.bathymetry.range);
    EXPECT_EQ(actual.input.medium.bathymetry.waterDepth, expected.input.medium.bathymetry.waterDepth);
    EXPECT_EQ(actual.input.medium.soundSpeed.range, expected.input.medium.soundSpeed.range);
    EXPECT_EQ(actual.input.medium.soundSpeed.depth, expected.input.medium.soundSpeed.depth);
    EXPECT_EQ(actual.input.medium.soundSpeed.speed, expected.input.medium.soundSpeed.speed);
    EXPECT_EQ(actual.input.medium.bottomRange, expected.input.medium.bottomRange);
    ASSERT_EQ(actual.input.medium.bottomMaterials.size(), expected.input.medium.bottomMaterials.size());
    for (std::size_t index = 0; index < actual.input.medium.bottomMaterials.size(); ++index) {
        const auto& material = actual.input.medium.bottomMaterials[index];
        const auto& original = expected.input.medium.bottomMaterials[index];
        EXPECT_EQ(material.compressionalSpeed, original.compressionalSpeed);
        EXPECT_EQ(material.compressionalAttenuation, original.compressionalAttenuation);
        EXPECT_EQ(material.shearSpeed, original.shearSpeed);
        EXPECT_EQ(material.shearAttenuation, original.shearAttenuation);
        EXPECT_EQ(material.density, original.density);
    }
    EXPECT_EQ(actual.input.grid.endDepth, expected.input.grid.endDepth);
    EXPECT_EQ(actual.input.grid.depthCount, expected.input.grid.depthCount);
    EXPECT_EQ(actual.input.grid.rangeCount, expected.input.grid.rangeCount);
    EXPECT_EQ(actual.effective.step, expected.effective.step);
    EXPECT_EQ(actual.preparation.warnings, expected.preparation.warnings);
}

TEST(TypedEnvironmentPreparationTest, InvalidDepthIsRejectedWithoutAbsOrDefault)
{
    for (double value : {0.0, 9.0, -300.0, std::numeric_limits<double>::quiet_NaN()}) {
        auto prepared =
            PrepareSection(Sound(), environment::BathymetrySection{{0.0, 2000.0}, {value, 310.0}}, Parameters(), {});
        ASSERT_TRUE(std::holds_alternative<PreparationFailure>(prepared));
        EXPECT_EQ(std::get<PreparationFailure>(prepared).code, PreparationCode::kDataError);
    }
}

TEST(TypedEnvironmentPreparationTest, RawMaterialNanRetainsExistingPreparationFailure)
{
    auto parameters = Parameters();
    parameters.bottomMaterials.front().compressionalAttenuation = std::numeric_limits<double>::quiet_NaN();
    auto prepared = PrepareSection(
        Sound(), environment::BathymetrySection{{0.0, 2000.0}, {300.0, 310.0}}, std::move(parameters), {}
    );
    ASSERT_TRUE(std::holds_alternative<PreparationFailure>(prepared));
    EXPECT_EQ(std::get<PreparationFailure>(prepared).code, PreparationCode::kInvalidInput);
}
}  // namespace
}  // namespace dcp::acoustic

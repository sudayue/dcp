#include <cmath>
#include <limits>
#include <variant>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"
#include "support/acoustic/AllocationTracker.h"

namespace {
using namespace dcp::acoustic;
SectionInput ExampleInput()
{
    SectionInput input;
    input.frequency = 1000.0;
    input.sourceDepth = 200.0;
    input.grid = {0.0, 567.0, 8, 0.0, 500.0, 6};
    input.solver.settings.boxRange = 1567.123456789;
    input.solver.settings.boxDepth = 1000.123456789;
    input.medium.soundSpeed = {{}, {0.0, 1000.0}, {1499.25, 1520.123456789}};
    input.medium.bathymetry = {{}, {600.0}};
    input.medium.bottomMaterials = {{1650.0, 0.5, 0.0, 0.0, 1.8}};
    return input;
}
TEST(InputContractTest, PreservesOriginalAxisOrderAndSinglePointStart)
{
    EXPECT_EQ(InputContract::Axis(13.0, 18.0, 1), std::vector<double>{13.0});
    const auto axis = InputContract::Axis(0.0, 567.0, 8);
    ASSERT_EQ(axis.size(), 8U);
    EXPECT_DOUBLE_EQ(axis[3], 3.0 * (567.0 / 7.0));
    EXPECT_DOUBLE_EQ(axis.back(), 567.0);
    EXPECT_TRUE(InputContract::MatchesAxis(axis, 0.0, 567.0, 8));
    EXPECT_FALSE(InputContract::MatchesAxis(axis, 0.0, 567.0, 7));
    EXPECT_THROW(InputContract::Axis(0.0, 1.0, 0), std::invalid_argument);
}
TEST(InputContractTest, QuantizesOnceAndKeepsRawRequestUnchanged)
{
    auto input = ExampleInput();
    const auto checked = InputContract::Check(input);
    ASSERT_TRUE(std::holds_alternative<InputContract>(checked));
    const auto& result = std::get<InputContract>(checked);
    EXPECT_TRUE(result.automaticStep);
    EXPECT_DOUBLE_EQ(result.step, 50.0);
    EXPECT_DOUBLE_EQ(result.boxRange, static_cast<float>(input.solver.settings.boxRange / 1000.0) * 1000.0);
    EXPECT_DOUBLE_EQ(input.solver.settings.step, 0.0);
    input.grid.depthCount = 1;
    input.grid.startDepth = 123.45;
    const auto single = InputContract::Check(input);
    ASSERT_TRUE(std::holds_alternative<InputContract>(single));
    EXPECT_DOUBLE_EQ(std::get<InputContract>(single).step, 123.45 / 10.0f);
    input.grid.startDepth = 0.0;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
}
TEST(InputContractTest, SelectsTwoDimensionalInterpolationAndPreservesOriginalTailExtrapolation)
{
    auto input = ExampleInput();
    input.medium.soundSpeed.range = {0.0, 2000.0};
    input.medium.soundSpeed.speed = {1500.0, 1501.0, 1520.0, 1521.0};
    const auto checked = InputContract::Check(input);
    ASSERT_TRUE(std::holds_alternative<InputContract>(checked));
    EXPECT_EQ(std::get<InputContract>(checked).soundSpeedInterpolation, SoundSpeedInterpolation::kQuadratic);
    input.medium.soundSpeed.range.back() = 500.0;
    EXPECT_TRUE(std::holds_alternative<InputContract>(InputContract::Check(input)));
    input.medium.soundSpeed.depth.back() = 100.0;
    input.solver.settings.boxDepth = 100.0;
    EXPECT_TRUE(std::holds_alternative<InputContract>(InputContract::Check(input)));
    input.medium.soundSpeed.speed[2] = -7.0;
    EXPECT_TRUE(std::holds_alternative<InputContract>(InputContract::Check(input)));
    input.medium.soundSpeed.speed[2] = std::numeric_limits<double>::infinity();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    auto oneDimensional = ExampleInput();
    oneDimensional.medium.soundSpeed.depth.back() = 100.0;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(oneDimensional)));
}
TEST(InputContractTest, RejectsInvalidEnumNonFiniteShapeAxesAndSource)
{
    const auto base = ExampleInput();
    auto input = base;
    // 故意模拟未经协议适配的非法枚举，验证内存输入信任入口。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    input.solver.settings.beamType = static_cast<BeamType>(99);
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.frequency = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.medium.soundSpeed.speed.pop_back();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.medium.soundSpeed.depth = {1000.0, 0.0};
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.sourceDepth = 600.0;
    EXPECT_TRUE(std::holds_alternative<InputContract>(InputContract::Check(input)));
    input.sourceDepth = 601.0;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
}
TEST(InputContractTest, ZeroWaterDepthAllowsBoundarySourcesAndKeepsInvalidDepthChecks)
{
    EXPECT_FALSE(InputContract::CheckSource(0.0, 0.0, {}));
    EXPECT_FALSE(InputContract::CheckSource(-1.0, 0.0, {}));
    EXPECT_TRUE(InputContract::CheckSource(1.0, 0.0, {}));
    EXPECT_TRUE(InputContract::CheckSource(-1.0, -1.0, {}));
    EXPECT_TRUE(InputContract::CheckSource(0.0, std::numeric_limits<double>::quiet_NaN(), {}));
    EXPECT_TRUE(InputContract::CheckSource(std::numeric_limits<double>::quiet_NaN(), 0.0, {}));
    EXPECT_TRUE(InputContract::CheckSource(0.0, std::numeric_limits<double>::infinity(), {}));
}
TEST(InputContractTest, ChecksGridOverflowAndLimits)
{
    auto input = ExampleInput();
    EXPECT_EQ(InputContract::ResultBytes(input.grid), (8U * (48U + 8U + 6U)));
    input.grid.rangeCount = std::numeric_limits<std::size_t>::max();
    EXPECT_FALSE(InputContract::ResultBytes(input.grid));
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = ExampleInput();
    input.grid.rangeCount = kMaxAcousticCells;
    input.grid.depthCount = 1;
    EXPECT_TRUE(InputContract::ResultBytes(input.grid));
    ++input.grid.rangeCount;
    EXPECT_FALSE(InputContract::ResultBytes(input.grid));
}
TEST(InputContractTest, AppliesEffectiveScalarsWithoutChangingArrayStorageOrRawInput)
{
    auto input = ExampleInput();
    input.solver.verticalArray.enabled = true;
    input.solver.verticalArray.actual.elementDepths = {200.0, 210.0};
    const auto checked = InputContract::Check(input);
    ASSERT_TRUE(std::holds_alternative<InputContract>(checked));
    auto parameters = input.solver;
    parameters.verticalArray.actual.elementDepths.reserve(16);
    const auto* data = parameters.verticalArray.actual.elementDepths.data();
    const auto capacity = parameters.verticalArray.actual.elementDepths.capacity();
    std::get<InputContract>(checked).ApplyTo(parameters);
    EXPECT_EQ(parameters.verticalArray.actual.elementDepths.data(), data);
    EXPECT_EQ(parameters.verticalArray.actual.elementDepths.capacity(), capacity);
    EXPECT_EQ(parameters.verticalArray.actual.elementDepths, input.solver.verticalArray.actual.elementDepths);
    EXPECT_DOUBLE_EQ(parameters.settings.step, 50.0);
    EXPECT_DOUBLE_EQ(input.solver.settings.step, 0.0);
}
TEST(InputContractTest, SuccessfulValidationAndApplicationAllocateNoStorage)
{
    auto input = ExampleInput();
    input.solver.verticalArray.enabled = true;
    input.solver.verticalArray.actual.elementDepths = {200.0, 210.0};
    auto parameters = input.solver;
    test_support::AllocationStats stats;
    bool valid = true;
    {
        test_support::AllocationScope scope;
        for (int repeat = 0; repeat < 10; ++repeat) {
            auto checked = InputContract::Check(input);
            if (const auto* contract = std::get_if<InputContract>(&checked)) {
                contract->ApplyTo(parameters);
            } else {
                valid = false;
            }
        }
        stats = scope.Stats();
    }
    ASSERT_TRUE(stats.complete);
    EXPECT_TRUE(valid);
    EXPECT_EQ(stats.allocationCount, 0U);
    EXPECT_EQ(stats.peakSize, 0U);
    EXPECT_DOUBLE_EQ(parameters.settings.step, 50.0);
}
TEST(InputContractTest, RejectsFloatOverflowCollapsedAnglesAndLostBoxCoverage)
{
    const auto base = ExampleInput();
    auto input = base;
    input.solver.settings.step = std::numeric_limits<double>::max();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.solver.settings.minLaunchAngle = 1.0;
    input.solver.settings.maxLaunchAngle = std::nextafter(1.0, 2.0);
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.solver.settings.boxRange = std::nextafter(input.grid.endRange, 1000.0);
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.solver.settings.boxDepth = std::nextafter(input.grid.endDepth, 1000.0);
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
}
TEST(InputContractTest, UsesInterpolatedWaterDepthAtSourceInsteadOfNegativeRangeStart)
{
    auto input = ExampleInput();
    input.medium.bathymetry = {{-100.0, 100.0, 600.0}, {100.0, 600.0, 600.0}};
    EXPECT_TRUE(std::holds_alternative<InputContract>(InputContract::Check(input)));
    input.sourceDepth = 400.0;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input.medium.bathymetry = {{-100.0, 100.0, 600.0}, {600.0, 100.0, 600.0}};
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
}
TEST(InputContractTest, SharesSupportedBeamMatrixAndCoherentArrayNormalization)
{
    auto input = ExampleInput();
    input.solver.settings.beamType = BeamType::kCervenyRayCentered;
    EXPECT_TRUE(InputContract::CheckParameters(input.solver));
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = ExampleInput();
    input.solver.settings.beamType = BeamType::kCervenyCartesian;
    for (const auto width : {BeamWidth::kNone, BeamWidth::kCerveny}) {
        input.solver.settings.beamWidth = width;
        EXPECT_TRUE(InputContract::CheckParameters(input.solver));
    }
    input = ExampleInput();
    input.solver.verticalArray.enabled = true;
    input.solver.verticalArray.elementCount = 2;
    input.solver.settings.fieldMode = FieldMode::kIncoherent;
    const auto checked = InputContract::Check(input);
    ASSERT_TRUE(std::holds_alternative<InputContract>(checked));
    EXPECT_EQ(std::get<InputContract>(checked).fieldMode, FieldMode::kCoherent);
    EXPECT_EQ(input.solver.settings.fieldMode, FieldMode::kIncoherent);
}
}  // namespace

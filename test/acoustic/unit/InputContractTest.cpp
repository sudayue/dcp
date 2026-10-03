#include <cmath>
#include <limits>
#include <variant>

#include <gtest/gtest.h>

#include "acoustic/InputContract.h"

namespace {
using namespace dcp::acoustic;
SectionInput ExampleInput()
{
    SectionInput input;
    input.frequencyHz = 1000.0;
    input.sourceDepthM = 200.0;
    input.grid = {0.0, 567.0, 8, 0.0, 500.0, 6};
    input.solver.boxRangeM = 1567.123456789;
    input.solver.boxDepthM = 1000.123456789;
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
    EXPECT_DOUBLE_EQ(result.effectiveParameters.stepM, 50.0);
    EXPECT_DOUBLE_EQ(
        result.effectiveParameters.boxRangeM, static_cast<float>(input.solver.boxRangeM / 1000.0) * 1000.0
    );
    EXPECT_DOUBLE_EQ(input.solver.stepM, 0.0);
    input.grid.depthCount = 1;
    input.grid.startDepthM = 123.45;
    const auto single = InputContract::Check(input);
    ASSERT_TRUE(std::holds_alternative<InputContract>(single));
    EXPECT_DOUBLE_EQ(std::get<InputContract>(single).effectiveParameters.stepM, 123.45 / 10.0f);
    input.grid.startDepthM = 0.0;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
}
TEST(InputContractTest, SelectsTwoDimensionalInterpolationAndRejectsMissingCoverage)
{
    auto input = ExampleInput();
    input.medium.soundSpeed.rangeM = {0.0, 2000.0};
    input.medium.soundSpeed.speedMps = {1500.0, 1501.0, 1520.0, 1521.0};
    const auto checked = InputContract::Check(input);
    ASSERT_TRUE(std::holds_alternative<InputContract>(checked));
    EXPECT_EQ(
        std::get<InputContract>(checked).effectiveParameters.soundSpeedInterpolation,
        SoundSpeedInterpolation::kQuadratic
    );
    input.medium.soundSpeed.rangeM.back() = 500.0;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
}
TEST(InputContractTest, RejectsInvalidEnumNonFiniteShapeAxesAndSource)
{
    const auto base = ExampleInput();
    auto input = base;
    // 故意模拟未经协议适配的非法枚举，验证内存输入信任入口。
    // NOLINTNEXTLINE(clang-analyzer-optin.core.EnumCastOutOfRange)
    input.solver.beamType = static_cast<BeamType>(99);
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.frequencyHz = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.medium.soundSpeed.speedMps.pop_back();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.medium.soundSpeed.depthM = {1000.0, 0.0};
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
    input = base;
    input.sourceDepthM = 600.0;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(input)));
}
TEST(InputContractTest, ChecksGridOverflowLimitsAndOwnedCapacity)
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
    input = ExampleInput();
    const auto before = std::get<InputContract>(InputContract::Check(input)).ownedInputBytes;
    input.medium.soundSpeed.speedMps.reserve(1000);
    EXPECT_GT(std::get<InputContract>(InputContract::Check(input)).ownedInputBytes, before);
}
}  // namespace

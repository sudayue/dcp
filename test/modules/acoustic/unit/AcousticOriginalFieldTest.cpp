#include <algorithm>
#include <limits>
#include <utility>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"

namespace dcp::acoustic {
namespace {
SectionField Field(std::size_t rows, std::size_t columns, double value)
{
    SectionField field;
    for (std::size_t index = 0; index < columns; ++index) {
        field.range.push_back(100.0 * index);
    }
    for (std::size_t index = 0; index < rows; ++index) {
        field.depth.push_back(10.0 * index);
    }
    field.tl.assign(rows * columns, value);
    field.minTl = value;
    field.displayMinTl = 20.0;
    return field;
}
TEST(AcousticOriginalFieldTest, ConstantFieldKeepsSeventyLayersAndOriginalIndexAxis)
{
    NoPropagationSpec specification;
    specification.rangeStep = 100.1;
    specification.rangeCount = 51;
    specification.depthStep = 10.0;
    auto result = MakeConstantField(specification);
    ASSERT_TRUE(std::holds_alternative<SectionField>(result));
    const auto& field = std::get<SectionField>(result);
    EXPECT_EQ(field.depth.size(), 70U);
    EXPECT_EQ(field.tl.size(), 3570U);
    EXPECT_EQ(field.minTl, 160.0);
    EXPECT_EQ(field.displayMinTl, 160.0);
    EXPECT_EQ(field.effectiveParameters, specification.solver);
    for (std::size_t index = 0; index < field.range.size(); ++index) {
        EXPECT_EQ(field.range[index], specification.rangeStep * index);
    }
    EXPECT_TRUE(std::all_of(field.tl.begin(), field.tl.end(), [](double value) { return value == 160.0; }));
}
TEST(AcousticOriginalFieldTest, IndexedAverageUsesTransmitGridAndOriginalReceiveTail)
{
    auto receive = Field(70, 2, 20.0);
    auto transmit = Field(101, 2, 40.0);
    receive.displayMinTl = 160.0;
    transmit.displayMinTl = 10.0;
    transmit.range = {0.0, 105.0};
    const auto* storage = transmit.tl.data();
    auto result = AverageFields(std::move(receive), std::move(transmit));
    ASSERT_TRUE(std::holds_alternative<SectionField>(result));
    const auto& field = std::get<SectionField>(result);
    EXPECT_EQ(field.tl.data(), storage);
    EXPECT_EQ(field.range, (std::vector<double>{0.0, 105.0}));
    EXPECT_EQ(field.depth.size(), 101U);
    EXPECT_EQ(field.minTl, 30.0);
    EXPECT_EQ(field.displayMinTl, 85.0);
    for (std::size_t index = 0; index < field.tl.size(); ++index) {
        EXPECT_EQ(field.tl[index], index < 140 ? 30.0 : 100.0);
    }
}
TEST(AcousticOriginalFieldTest, ReverseRoleGridDoesNotAppendReceiveLayers)
{
    auto result = AverageFields(Field(101, 2, 20.0), Field(70, 2, 160.0));
    ASSERT_TRUE(std::holds_alternative<SectionField>(result));
    const auto& field = std::get<SectionField>(result);
    EXPECT_EQ(field.depth.size(), 70U);
    EXPECT_EQ(field.tl.size(), 140U);
    EXPECT_TRUE(std::all_of(field.tl.begin(), field.tl.end(), [](double value) { return value == 90.0; }));
}
TEST(AcousticOriginalFieldTest, PrefixCropRetainsDisplayAndFirstZeroChoice)
{
    auto input = Field(101, 2, 40.0);
    input.displayMinTl = 100.0;
    input.tl.back() = 10.0;
    auto cropped = CropField(input, 70);
    ASSERT_TRUE(std::holds_alternative<SectionField>(cropped));
    const auto& field = std::get<SectionField>(cropped);
    EXPECT_EQ(field.depth.size(), 70U);
    EXPECT_EQ(field.depth.back(), 690.0);
    EXPECT_EQ(field.tl.size(), 140U);
    EXPECT_EQ(field.minTl, 40.0);
    EXPECT_EQ(field.displayMinTl, 100.0);
    auto empty = CropField(std::move(input), 0);
    ASSERT_TRUE(std::holds_alternative<SectionField>(empty));
    EXPECT_TRUE(std::get<SectionField>(empty).depth.empty());
    EXPECT_TRUE(std::get<SectionField>(empty).tl.empty());
    EXPECT_EQ(std::get<SectionField>(empty).displayMinTl, 100.0);
}
TEST(AcousticOriginalFieldTest, MalformedShapesAndUnsafeCapacityFailExplicitly)
{
    auto incomplete = Field(70, 2, 40.0);
    incomplete.tl.pop_back();
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(AverageFields(incomplete, Field(101, 2, 40.0))));
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(CropField(std::move(incomplete), 0)));
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(AverageFields(Field(70, 3, 40.0), Field(101, 2, 40.0))));
    EXPECT_TRUE(std::holds_alternative<ResultFailure>(CropField(Field(70, 2, 40.0), 71)));
    NoPropagationSpec specification;
    specification.rangeStep = 100.0;
    specification.depthStep = 10.0;
    specification.rangeCount = kMaxAcousticCells;
    EXPECT_TRUE(std::holds_alternative<InputFailure>(MakeConstantField(specification)));
    specification.rangeCount = 51;
    specification.depthStep = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(MakeConstantField(std::move(specification))));
}
}  // namespace
}  // namespace dcp::acoustic

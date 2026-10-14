#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "execution/FastAcousticResult.h"

namespace dcp::fast_acoustic {
namespace {

TEST(FastAcousticResultTest, GoldenHeaderAndBinary64UseLittleEndian)
{
    const FastAcousticResult field{1, 1, 2, {1.0}};
    const auto encoded = EncodeFastAcousticResult(field);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const std::array<unsigned char, 40> expected{'B', 'T', 'L', '1', 1, 0, 32, 0, 1, 0, 0,    0,   1, 0,
                                                 0,   0,   2,   0,   0, 0, 1,  0, 0, 0, 8,    0,   0, 0,
                                                 0,   0,   0,   0,   0, 0, 0,  0, 0, 0, 0xf0, 0x3f};
    const auto& bytes = std::get<std::string>(encoded);
    ASSERT_EQ(bytes.size(), expected.size());
    for (std::size_t index = 0; index < expected.size(); ++index) {
        EXPECT_EQ(static_cast<unsigned char>(bytes[index]), expected[index]) << index;
    }
}

TEST(FastAcousticResultTest, PayloadPreservesDepthMajorOrderAndSignedZero)
{
    const FastAcousticResult field{2, 2, 4, {0.0, -0.0, -2.5, 161.0}};
    const auto encoded = EncodeFastAcousticResult(field);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& bytes = std::get<std::string>(encoded);
    ASSERT_EQ(bytes.size(), 64U);
    EXPECT_EQ(bytes[8], '\2');
    EXPECT_EQ(bytes[12], '\2');
    EXPECT_EQ(bytes[16], '\4');
    EXPECT_EQ(bytes[24], '\40');
    const std::array<unsigned char, 32> expected{0, 0, 0, 0, 0, 0, 0,    0,    0, 0, 0, 0, 0, 0,    0,    0x80,
                                                 0, 0, 0, 0, 0, 0, 0x04, 0xc0, 0, 0, 0, 0, 0, 0x20, 0x64, 0x40};
    for (std::size_t index = 0; index < expected.size(); ++index) {
        EXPECT_EQ(static_cast<unsigned char>(bytes[kFieldHeaderSize + index]), expected[index]) << index;
    }
}

TEST(FastAcousticResultTest, RejectsEmptyDimensionsMissingValuesAndNonFiniteFields)
{
    for (const auto& field : std::array<FastAcousticResult, 6>{
             FastAcousticResult{0, 1, 1, {}}, FastAcousticResult{1, 0, 1, {}}, FastAcousticResult{1, 1, 0, {0.0}},
             FastAcousticResult{1, 2, 1, {0.0}}, FastAcousticResult{1, 1, 1, {std::numeric_limits<double>::infinity()}},
             FastAcousticResult{1, 1, 1, {std::numeric_limits<double>::quiet_NaN()}}
         }) {
        const auto encoded = EncodeFastAcousticResult(field);
        ASSERT_TRUE(std::holds_alternative<FastAcousticEncodingFailure>(encoded));
        EXPECT_EQ(
            std::get<FastAcousticEncodingFailure>(encoded).code, FastAcousticEncodingFailureCode::kInvalidArgument
        );
    }
}

TEST(FastAcousticResultTest, AppliesCallerByteBudgetAndGridHardLimitBeforeAllocation)
{
    const FastAcousticResult field{1, 1, 1, {1.0}};
    EXPECT_TRUE(std::holds_alternative<std::string>(EncodeFastAcousticResult(field, 40)));
    for (const auto budget : std::array<std::size_t, 3>{0, 32, 39}) {
        const auto rejected = EncodeFastAcousticResult(field, budget);
        ASSERT_TRUE(std::holds_alternative<FastAcousticEncodingFailure>(rejected));
        EXPECT_EQ(std::get<FastAcousticEncodingFailure>(rejected).code, FastAcousticEncodingFailureCode::kCapacity);
    }
    for (const auto& oversized : std::array<FastAcousticResult, 2>{
             FastAcousticResult{4000001, 1, 1, {}},
             FastAcousticResult{
                 std::numeric_limits<std::uint32_t>::max(), std::numeric_limits<std::uint32_t>::max(), 1, {}
             }
         }) {
        const auto rejected = EncodeFastAcousticResult(oversized, std::numeric_limits<std::size_t>::max());
        ASSERT_TRUE(std::holds_alternative<FastAcousticEncodingFailure>(rejected));
        EXPECT_EQ(std::get<FastAcousticEncodingFailure>(rejected).code, FastAcousticEncodingFailureCode::kCapacity);
    }
}

}  // namespace
}  // namespace dcp::fast_acoustic

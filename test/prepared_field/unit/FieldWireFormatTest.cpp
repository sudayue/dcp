#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "prepared_field/FieldWireFormat.h"

namespace dcp::prepared_field {
namespace {

TEST(FieldWireFormatTest, GoldenHeaderAndBinary64UseLittleEndian)
{
    const FastAcousticResult field{1, 1, 2, {1.0}};
    const auto encoded = FieldWireFormat::Encode(field);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const std::array<unsigned char, 40> expected{'B', 'T', 'L', '1', 1, 0, 32, 0, 1, 0, 0,    0,   1, 0,
                                                 0,   0,   2,   0,   0, 0, 1,  0, 0, 0, 8,    0,   0, 0,
                                                 0,   0,   0,   0,   0, 0, 0,  0, 0, 0, 0xf0, 0x3f};
    const auto& bytes = std::get<std::string>(encoded);
    ASSERT_EQ(bytes.size(), expected.size());
    for (std::size_t index = 0; index < expected.size(); ++index) {
        EXPECT_EQ(static_cast<unsigned char>(bytes[index]), expected[index]) << index;
    }
    const auto decoded = FieldWireFormat::Decode(bytes);
    ASSERT_TRUE(std::holds_alternative<FastAcousticResult>(decoded));
    EXPECT_EQ(std::get<FastAcousticResult>(decoded).TLout.front(), 1.0);
}

TEST(FieldWireFormatTest, RoundTripPreservesDepthMajorFieldAndExactDoubleBits)
{
    const FastAcousticResult field{2, 3, 4, {0.0, -0.0, -2.5, 161.0, 1.0e-200, 1.0e200}};
    const auto encoded = FieldWireFormat::Encode(field);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto decoded = FieldWireFormat::Decode(std::get<std::string>(encoded));
    ASSERT_TRUE(std::holds_alternative<FastAcousticResult>(decoded));
    const auto& result = std::get<FastAcousticResult>(decoded);
    EXPECT_EQ(result.NRz, field.NRz);
    EXPECT_EQ(result.NRr, field.NRr);
    EXPECT_EQ(result.NumThreads, field.NumThreads);
    ASSERT_EQ(result.TLout.size(), field.TLout.size());
    EXPECT_EQ(std::memcmp(result.TLout.data(), field.TLout.data(), field.TLout.size() * sizeof(double)), 0);
}

TEST(FieldWireFormatTest, RejectsEmptyDimensionsMissingValuesAndNonFiniteFields)
{
    for (const auto& field : std::array<FastAcousticResult, 6>{
             FastAcousticResult{0, 1, 1, {}}, FastAcousticResult{1, 0, 1, {}}, FastAcousticResult{1, 1, 0, {0.0}},
             FastAcousticResult{1, 2, 1, {0.0}}, FastAcousticResult{1, 1, 1, {std::numeric_limits<double>::infinity()}},
             FastAcousticResult{1, 1, 1, {std::numeric_limits<double>::quiet_NaN()}}
         }) {
        const auto encoded = FieldWireFormat::Encode(field);
        ASSERT_TRUE(std::holds_alternative<FieldWireFailure>(encoded));
        EXPECT_EQ(std::get<FieldWireFailure>(encoded).code, FieldWireFailureCode::kInvalidArgument);
    }
}

TEST(FieldWireFormatTest, RejectsUnknownHeaderAndZeroFields)
{
    const auto encoded = FieldWireFormat::Encode({1, 1, 1, {10.0}});
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& original = std::get<std::string>(encoded);
    for (const auto offset : std::array<std::size_t, 8>{0, 4, 6, 8, 12, 16, 20, 22}) {
        auto bytes = original;
        bytes[offset] = offset == 22 ? '\1' : '\0';
        const auto decoded = FieldWireFormat::Decode(bytes);
        ASSERT_TRUE(std::holds_alternative<FieldWireFailure>(decoded)) << offset;
        EXPECT_EQ(std::get<FieldWireFailure>(decoded).code, FieldWireFailureCode::kInvalidArgument) << offset;
    }
}

TEST(FieldWireFormatTest, RejectsTruncationTrailingBytesAndPayloadLengthMismatch)
{
    const auto encoded = FieldWireFormat::Encode({1, 1, 1, {10.0}});
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& original = std::get<std::string>(encoded);
    for (std::size_t length = 0; length < original.size(); ++length) {
        EXPECT_TRUE(std::holds_alternative<FieldWireFailure>(FieldWireFormat::Decode(original.substr(0, length))));
    }
    EXPECT_TRUE(std::holds_alternative<FieldWireFailure>(FieldWireFormat::Decode(original + '\0')));
    auto badSize = original;
    badSize[24] = '\0';
    EXPECT_TRUE(std::holds_alternative<FieldWireFailure>(FieldWireFormat::Decode(badSize)));
    auto nonFinite = original;
    const std::array<unsigned char, 8> infinity{0, 0, 0, 0, 0, 0, 0xf0, 0x7f};
    for (std::size_t index = 0; index < infinity.size(); ++index) {
        nonFinite[kFieldHeaderSize + index] = static_cast<char>(infinity[index]);
    }
    EXPECT_TRUE(std::holds_alternative<FieldWireFailure>(FieldWireFormat::Decode(nonFinite)));
}

TEST(FieldWireFormatTest, AppliesCallerByteBudgetAndGridHardLimitBeforeAllocation)
{
    const FastAcousticResult field{1, 1, 1, {1.0}};
    const auto encoded = FieldWireFormat::Encode(field, 40);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    for (const auto budget : std::array<std::size_t, 3>{0, 32, 39}) {
        const auto encodedFailure = FieldWireFormat::Encode(field, budget);
        ASSERT_TRUE(std::holds_alternative<FieldWireFailure>(encodedFailure));
        EXPECT_EQ(std::get<FieldWireFailure>(encodedFailure).code, FieldWireFailureCode::kCapacity);
        const auto decodedFailure = FieldWireFormat::Decode(std::get<std::string>(encoded), budget);
        ASSERT_TRUE(std::holds_alternative<FieldWireFailure>(decodedFailure));
        EXPECT_EQ(std::get<FieldWireFailure>(decodedFailure).code, FieldWireFailureCode::kCapacity);
    }
    const auto tooManyCells = FieldWireFormat::Encode({4000001, 1, 1, {}}, std::numeric_limits<std::size_t>::max());
    ASSERT_TRUE(std::holds_alternative<FieldWireFailure>(tooManyCells));
    EXPECT_EQ(std::get<FieldWireFailure>(tooManyCells).code, FieldWireFailureCode::kCapacity);
    auto oversizedGrid = std::get<std::string>(encoded);
    for (std::size_t offset = 8; offset < 16; ++offset) {
        oversizedGrid[offset] = static_cast<char>(0xff);
    }
    const auto decodedFailure = FieldWireFormat::Decode(oversizedGrid);
    ASSERT_TRUE(std::holds_alternative<FieldWireFailure>(decodedFailure));
    EXPECT_EQ(std::get<FieldWireFailure>(decodedFailure).code, FieldWireFailureCode::kCapacity);
}

}  // namespace
}  // namespace dcp::prepared_field

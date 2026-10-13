#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "acoustic_calculation_v1.pb.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "support/acoustic/AllocationTracker.h"

namespace dcp::acoustic {
namespace {
CompletedResult ExampleResult()
{
    CompletedResult result;
    result.calculationId = "calculation.1";
    result.implementation = {"dcp.acoustic", "3.0.0", std::string(64, 'a')};
    TlSection section;
    section.bearing = 350.0;
    section.frequency = 1000.0;
    section.sourceDepths = {30.0};
    section.range = {0.0, 283.5, 567.0};
    section.depth = {0.0, 100.0};
    section.tl = {std::nextafter(55.123456789, 60.0), 70.0, 80.0, 60.0, 55.0, 100.0};
    section.minTl = 55.0;
    section.displayMinTl = 10.0;
    section.effectiveParameters.emplace_back();
    section.provenance = {{"sound", "sound_speed", "frozen-file", 2, true}};
    section.preparationRule = "existing-preparation-v1";
    section.warnings = {"实际准备告警"};
    result.sections = {section, section};
    result.executions = {
        {0, SourceRole::kSingle, "child.0", result.implementation, "solve_section", "instance.0"},
        {1, SourceRole::kSingle, "child.1", result.implementation, "solve_section", "instance.1"}
    };
    return result;
}
TEST(CalculationCodecTest, OrdinaryProtobufConsumerKeepsRepeatedBearingsDoubleAxesAndActualReceipts)
{
    const auto result = ExampleResult();
    const auto encoded = EncodeCalculationResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    v1::CalculationResult decoded;
    ASSERT_TRUE(decoded.ParseFromString(std::get<std::string>(encoded)));
    EXPECT_EQ(decoded.protocol_version(), 1U);
    ASSERT_EQ(decoded.sections_size(), 2);
    EXPECT_EQ(decoded.sections(0).bearing(), decoded.sections(1).bearing());
    EXPECT_EQ(decoded.sections(0).range(1), 283.5);
    EXPECT_EQ(decoded.sections(0).tl(0), result.sections[0].tl[0]);
    EXPECT_EQ(decoded.sections(0).provenance(0).time_index(), 2U);
    EXPECT_TRUE(decoded.sections(0).provenance(0).observations_applied());
    ASSERT_EQ(decoded.executions_size(), 2);
    EXPECT_EQ(decoded.executions(1).section_index(), 1U);
    EXPECT_EQ(decoded.executions(1).task_id(), "child.1");
    EXPECT_EQ(decoded.executions(1).plugin_instance_id(), "instance.1");
}

TEST(CalculationCodecTest, PackedArraysKeepGeneratedProtobufBytesIncludingSignedZeroAndExtremes)
{
    auto result = ExampleResult();
    result.sections.resize(1);
    result.executions.resize(1);
    auto& section = result.sections.front();
    section.range = {-0.0, std::numeric_limits<double>::denorm_min(), std::numeric_limits<double>::max()};
    section.tl = {
        -0.0,
        std::numeric_limits<double>::denorm_min(),
        -std::numeric_limits<double>::denorm_min(),
        std::nextafter(1.0, 2.0),
        std::numeric_limits<double>::max(),
        -std::numeric_limits<double>::max()
    };
    v1::CalculationSection arrays;
    arrays.mutable_range()->Add(section.range.begin(), section.range.end());
    arrays.mutable_depth()->Add(section.depth.begin(), section.depth.end());
    arrays.mutable_tl()->Add(section.tl.begin(), section.tl.end());
    const std::string expected = arrays.SerializeAsString();
    ASSERT_FALSE(expected.empty());
    const auto encoded = EncodeCalculationResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& bytes = std::get<std::string>(encoded);
    ASSERT_GE(bytes.size(), expected.size());
    EXPECT_EQ(bytes.compare(bytes.size() - expected.size(), expected.size(), expected), 0);
    v1::CalculationResult decoded;
    ASSERT_TRUE(decoded.ParseFromString(bytes));
    EXPECT_TRUE(std::signbit(decoded.sections(0).range(0)));
    EXPECT_TRUE(std::signbit(decoded.sections(0).tl(0)));
}

TEST(CalculationCodecTest, AcceptsExactPhysicalCellLimitAndRejectsOneExtraRow)
{
    auto result = ExampleResult();
    result.sections.resize(1);
    result.executions.resize(1);
    auto& section = result.sections.front();
    section.range.resize(4096);
    section.depth.resize(512);
    for (std::size_t index = 0; index < section.range.size(); ++index) {
        section.range[index] = static_cast<double>(index);
    }
    for (std::size_t index = 0; index < section.depth.size(); ++index) {
        section.depth[index] = static_cast<double>(index);
    }
    section.tl.assign(2 * 1024 * 1024, 55.0);
    EXPECT_TRUE(std::holds_alternative<std::string>(EncodeCalculationResult(result)));
    section.depth.push_back(512.0);
    section.tl.resize(4096 * 513, 55.0);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
}

TEST(CalculationCodecTest, AcceptsExactSectionMetadataLimitAndRejectsOneExtraByte)
{
    auto result = ExampleResult();
    auto encoded = EncodeCalculationResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    v1::CalculationResult decoded;
    ASSERT_TRUE(decoded.ParseFromString(std::get<std::string>(encoded)));
    auto metadata = decoded.sections(0);
    metadata.clear_range();
    metadata.clear_depth();
    metadata.clear_tl();
    metadata.clear_warnings();
    for (int index = 0; index < 32; ++index) {
        metadata.add_warnings(std::string(1000, 'x'));
    }
    auto* padding = metadata.add_warnings();
    while (metadata.ByteSizeLong() < 32768 && padding->size() < 1024) {
        padding->push_back('x');
    }
    ASSERT_EQ(metadata.ByteSizeLong(), 32768U);
    auto& warnings = result.sections.front().warnings;
    warnings.assign(metadata.warnings().begin(), metadata.warnings().end());
    EXPECT_TRUE(std::holds_alternative<std::string>(EncodeCalculationResult(result)));
    warnings.back().push_back('x');
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
}
TEST(CalculationCodecTest, RejectsMissingReceiptPhysicalShapeAndExactPublicationBudget)
{
    auto result = ExampleResult();
    const auto encoded = EncodeCalculationResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(
        EncodeCalculationResult(result, std::get<std::string>(encoded).size() - 1)
    ));
    result.executions.pop_back();
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    result.sections[0].tl.pop_back();
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    result.sections[0].tl[0] = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
}
TEST(CalculationCodecTest, EncodesLargeMatrixWithoutSecondFullProtobufArray)
{
    auto result = ExampleResult();
    result.sections.resize(1);
    result.executions.resize(1);
    auto& section = result.sections[0];
    section.range.resize(1024);
    section.depth.resize(1024);
    for (std::size_t index = 0; index < 1024; ++index) {
        section.range[index] = static_cast<double>(index);
        section.depth[index] = static_cast<double>(index);
    }
    section.tl.assign(1024 * 1024, 72.123456789);
    test_support::AllocationScope allocations;
    const auto encoded = EncodeCalculationResult(result);
    const auto stats = allocations.Stats();
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    ASSERT_TRUE(stats.complete);
    EXPECT_LT(stats.peakSize, std::get<std::string>(encoded).size() + 128 * 1024);
}
}  // namespace
}  // namespace dcp::acoustic

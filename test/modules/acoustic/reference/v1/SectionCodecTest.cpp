#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <variant>

#include <gtest/gtest.h>

#include "AcousticProtocol.h"
#include "acoustic_section_v1.pb.h"
#include "support/acoustic/AllocationTracker.h"

namespace {
using namespace dcp::acoustic::reference_v1;
namespace v1 = dcp::acoustic::v1;
namespace test_support = dcp::acoustic::test_support;
SectionTaskMessage ExampleTask()
{
    SectionTaskMessage task;
    task.identity.calculationId = "calculate.1";
    task.identity.taskId = "section.2";
    task.identity.sectionIndex = 2;
    task.identity.sourceRole = SourceRole::kTransmit;
    task.identity.bearing = 350.0;
    task.input.frequency = 1000.0;
    task.input.sourceDepth = 200.0;
    task.input.grid = {0.0, 567.0, 8, 0.0, 500.0, 6};
    task.input.solver.boxRange = 1567.0;
    task.input.solver.boxDepth = 1000.0;
    task.input.medium.soundSpeed = {{}, {0.0, 1000.0}, {1499.25, 1520.123456789}};
    task.input.medium.bathymetry = {{}, {600.0}};
    task.input.medium.bottomMaterials = {{1650.0, 0.5, 0.0, 0.0, 1.8}};
    task.preparation.provenance = {{"原始声速", "sound_speed", "sha256:source", 0, true}};
    task.preparation.warnings = {"已填补声速缺测尾部"};
    return task;
}
SectionResultMessage ExampleResult()
{
    const auto task = ExampleTask();
    SectionResultMessage result;
    result.identity = task.identity;
    result.output.frequency = task.input.frequency;
    result.output.sourceDepth = task.input.sourceDepth;
    result.output.field.range = {0.0, 283.5, 567.0};
    result.output.field.depth = {0.0, 500.0};
    result.output.field.tl = {std::nextafter(55.123456789, 60.0), 70.0, 80.0, 60.0, 55.0, 100.0};
    result.output.field.minTl = 55.0;
    result.output.field.displayMinTl = 10.0;
    result.output.field.effectiveParameters = task.input.solver;
    result.output.preparation = task.preparation;
    return result;
}
std::variant<std::string, SectionCodecFailure> EncodeExampleTask()
{
    const auto task = ExampleTask();
    return SectionCodec::EncodeTask(task.identity, task.preparation, task.input);
}
TEST(SectionCodecTest, PreservesFrozenV1Frames)
{
    const auto read = [](const char* name) {
        std::ifstream stream(std::string(DCP_ACOUSTIC_FIXTURE_DIRECTORY) + "/" + name, std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    };
    const auto task = read("task-v1.bin");
    const auto result = read("result-v1.bin");
    ASSERT_FALSE(task.empty());
    ASSERT_FALSE(result.empty());
    EXPECT_EQ(std::get<std::string>(EncodeExampleTask()), task);
    EXPECT_EQ(std::get<std::string>(SectionCodec::EncodeResult(ExampleResult())), result);
    EXPECT_TRUE(std::holds_alternative<SectionTaskMessage>(SectionCodec::DecodeTask(task)));
    EXPECT_TRUE(std::holds_alternative<SectionResultMessage>(SectionCodec::DecodeResult(result)));
}
TEST(SectionCodecTest, OwnsRoundTripIdentityParametersEnvironmentAndProvenance)
{
    const auto task = ExampleTask();
    auto encoded = SectionCodec::EncodeTask(task.identity, task.preparation, task.input);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    auto& bytes = std::get<std::string>(encoded);
    EXPECT_NE(bytes.find('\0'), std::string::npos);
    auto decoded = SectionCodec::DecodeTask(bytes);
    ASSERT_TRUE(std::holds_alternative<SectionTaskMessage>(decoded));
    bytes.clear();
    const auto& output = std::get<SectionTaskMessage>(decoded);
    EXPECT_EQ(output.identity, task.identity);
    EXPECT_EQ(output.input.solver, task.input.solver);
    EXPECT_EQ(output.input.medium.soundSpeed.speed, task.input.medium.soundSpeed.speed);
    EXPECT_EQ(output.input.medium.bottomMaterials[0].density, 1.8);
    EXPECT_EQ(output.preparation, task.preparation);
}
TEST(SectionCodecTest, KeepsAllDoubleValuesAndActualAxesWithoutJsonConversion)
{
    const auto result = ExampleResult();
    const auto encoded = SectionCodec::EncodeResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto decoded = SectionCodec::DecodeResult(std::get<std::string>(encoded));
    ASSERT_TRUE(std::holds_alternative<SectionResultMessage>(decoded));
    const auto& output = std::get<SectionResultMessage>(decoded);
    EXPECT_EQ(output.output.field.tl, result.output.field.tl);
    EXPECT_EQ(output.output.field.range, result.output.field.range);
    EXPECT_EQ(output.output.field.depth, result.output.field.depth);
    EXPECT_EQ(output.identity, result.identity);
    EXPECT_EQ(output.output.field.effectiveParameters, result.output.field.effectiveParameters);
    EXPECT_DOUBLE_EQ(output.output.field.minTl, result.output.field.minTl);
    EXPECT_DOUBLE_EQ(output.output.field.displayMinTl, result.output.field.displayMinTl);
    EXPECT_EQ(output.output.preparation, result.output.preparation);
}
TEST(SectionCodecTest, RejectsUnknownVersionTruncationMissingFieldsAndEnum)
{
    const auto encoded = EncodeExampleTask();
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& bytes = std::get<std::string>(encoded);
    v1::SectionTask wire;
    ASSERT_TRUE(wire.ParseFromString(bytes));
    wire.set_protocol_version(2);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(wire.SerializeAsString())));
    wire.set_protocol_version(1);
    wire.mutable_solver()->set_beam_type(99);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(wire.SerializeAsString())));
    wire.clear_environment();
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(wire.SerializeAsString())));
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(bytes.substr(0, bytes.size() - 1)))
    );
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask({})));
}
TEST(SectionCodecTest, RejectsIncorrectDimensionsStatisticsControlsAndOversizedFrame)
{
    auto task = ExampleTask();
    task.input.medium.soundSpeed.speed.pop_back();
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(
        SectionCodec::EncodeTask(task.identity, task.preparation, task.input)
    ));
    task = ExampleTask();
    task.input.grid.rangeCount = kMaxSectionGridCells + 1;
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(
        SectionCodec::EncodeTask(task.identity, task.preparation, task.input)
    ));
    task = ExampleTask();
    task.identity.taskId = std::string("a\0b", 3);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(
        SectionCodec::EncodeTask(task.identity, task.preparation, task.input)
    ));
    auto result = ExampleResult();
    result.output.field.minTl = 54.0;
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeResult(result)));
    result = ExampleResult();
    result.output.field.tl[1] = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeResult(result)));
    const std::string tooLarge(kMaxSectionMessageBytes + 1, 'x');
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(tooLarge)));
}
TEST(SectionCodecTest, RejectsExcessiveAndMalformedWarningsOnBothBusinessFrames)
{
    auto task = ExampleTask();
    task.preparation.warnings.assign(17, "超限告警");
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(
        SectionCodec::EncodeTask(task.identity, task.preparation, task.input)
    ));
    auto result = ExampleResult();
    result.output.preparation.warnings = {std::string(257, 'x')};
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeResult(result)));
    const auto encoded = SectionCodec::EncodeResult(ExampleResult());
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    v1::SectionResult wire;
    ASSERT_TRUE(wire.ParseFromString(std::get<std::string>(encoded)));
    wire.add_warnings("非法\n换行");
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(wire.SerializeAsString())));
}
void AppendVarint(std::string& output, std::uint64_t value)
{
    while (value >= 128) {
        output.push_back(static_cast<char>((value & 127U) | 128U));
        value >>= 7U;
    }
    output.push_back(static_cast<char>(value));
}
void AppendBytes(std::string& output, unsigned field, std::string_view value)
{
    AppendVarint(output, (field << 3U) | 2U);
    AppendVarint(output, value.size());
    output.append(value);
}
TEST(SectionCodecTest, RejectsRepeatedEmptyMessagesBeforeAllocatingProtobufObjects)
{
    // 先完成 protobuf 的固定描述初始化，计量只包含不可信帧的实际解码。
    ASSERT_TRUE(
        std::holds_alternative<SectionTaskMessage>(SectionCodec::DecodeTask(std::get<std::string>(EncodeExampleTask())))
    );
    std::string environment;
    for (std::size_t index = 0; index < 524288; ++index) {
        AppendBytes(environment, 4, {});
    }
    std::string bytes;
    AppendBytes(bytes, 5, environment);
    test_support::AllocationStats stats;
    bool rejected = false;
    {
        const test_support::AllocationScope allocations;
        const auto decoded = SectionCodec::DecodeTask(bytes);
        rejected = std::holds_alternative<SectionCodecFailure>(decoded);
        stats = allocations.Stats();
    }
    EXPECT_TRUE(rejected);
    EXPECT_TRUE(stats.complete);
    EXPECT_LT(stats.peakSize, 65536U);
}
TEST(SectionCodecTest, AccumulatesLimitsAcrossMergedEnvironmentAndPackedOrUnpackedArrays)
{
    auto bytes = std::get<std::string>(EncodeExampleTask());
    std::string environment;
    for (std::size_t index = 0; index < 32768; ++index) {
        AppendBytes(environment, 4, {});
    }
    AppendBytes(bytes, 5, environment);
    AppendBytes(bytes, 5, environment);
    auto decoded = SectionCodec::DecodeTask(bytes);
    ASSERT_TRUE(std::holds_alternative<SectionCodecFailure>(decoded));
    EXPECT_NE(std::get<SectionCodecFailure>(decoded).message.find("重复字段超限"), std::string::npos);

    bytes = std::get<std::string>(SectionCodec::EncodeResult(ExampleResult()));
    const std::string packed(65536 * sizeof(double), '\0');
    AppendBytes(bytes, 3, packed);
    AppendVarint(bytes, (3U << 3U) | 1U);
    bytes.append(sizeof(double), '\0');
    const auto result = SectionCodec::DecodeResult(bytes);
    ASSERT_TRUE(std::holds_alternative<SectionCodecFailure>(result));
    EXPECT_NE(std::get<SectionCodecFailure>(result).message.find("重复字段超限"), std::string::npos);
}
TEST(SectionCodecTest, BoundsUnknownFieldsAndTextButPreservesSmallExtensions)
{
    const auto normal = std::get<std::string>(SectionCodec::EncodeResult(ExampleResult()));
    auto bytes = normal;
    AppendBytes(bytes, 100, "未来字段");
    EXPECT_TRUE(std::holds_alternative<SectionResultMessage>(SectionCodec::DecodeResult(bytes)));
    bytes = normal;
    AppendBytes(bytes, 100, std::string(65536, 'x'));
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(bytes)));
    bytes = normal;
    for (std::size_t index = 0; index < 1025; ++index) {
        AppendVarint(bytes, 100U << 3U);
        AppendVarint(bytes, 1);
    }
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(bytes)));
    bytes = normal;
    AppendBytes(bytes, 10, std::string(129, 'x'));
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(bytes)));
    bytes = normal;
    AppendVarint(bytes, (3U << 3U) | 2U);
    AppendVarint(bytes, std::uint64_t{1} << 32U);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(bytes)));
}
}  // namespace

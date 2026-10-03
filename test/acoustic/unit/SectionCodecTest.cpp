#include <cmath>
#include <limits>
#include <string>
#include <variant>

#include <gtest/gtest.h>

#include "acoustic/Codec/SectionCodec.h"
#include "acoustic_section_v1.pb.h"

namespace {
using namespace dcp::acoustic;
SectionTask ExampleTask()
{
    SectionTask task;
    task.calculationId = "calculate.1";
    task.taskId = "section.2";
    task.sectionIndex = 2;
    task.sourceRole = SourceRole::kTransmit;
    task.bearingDeg = 350.0;
    task.frequencyHz = 1000.0;
    task.sourceDepthM = 200.0;
    task.grid = {0.0, 567.0, 8, 0.0, 500.0, 6};
    task.solver.boxRangeM = 1567.0;
    task.solver.boxDepthM = 1000.0;
    task.environment.soundSpeed = {{}, {0.0, 1000.0}, {1499.25, 1520.123456789}};
    task.environment.bathymetry = {{}, {600.0}};
    task.environment.bottomMaterials = {{1650.0, 0.5, 0.0, 0.0, 1.8}};
    task.environment.provenance = {{"原始声速", "sound_speed", "sha256:source", 0, true}};
    task.environment.warnings = {"已填补声速缺测尾部"};
    return task;
}
SectionResult ExampleResult()
{
    const auto task = ExampleTask();
    SectionResult result;
    result.calculationId = task.calculationId;
    result.taskId = task.taskId;
    result.sectionIndex = task.sectionIndex;
    result.sourceRole = task.sourceRole;
    result.bearingDeg = task.bearingDeg;
    result.frequencyHz = task.frequencyHz;
    result.sourceDepthM = task.sourceDepthM;
    result.rangeM = {0.0, 283.5, 567.0};
    result.depthM = {0.0, 500.0};
    result.tlDb = {std::nextafter(55.123456789, 60.0), 70.0, 80.0, 60.0, 55.0, 100.0};
    result.minTlDb = 55.0;
    result.displayMinTlDb = 10.0;
    result.effectiveParameters = task.solver;
    result.provenance = task.environment.provenance;
    result.preparationRule = task.environment.preparationRule;
    result.warnings = task.environment.warnings;
    return result;
}
TEST(SectionCodecTest, OwnsRoundTripIdentityParametersEnvironmentAndProvenance)
{
    const auto task = ExampleTask();
    auto encoded = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    auto& bytes = std::get<std::string>(encoded);
    EXPECT_NE(bytes.find('\0'), std::string::npos);
    auto decoded = SectionCodec::DecodeTask(bytes);
    ASSERT_TRUE(std::holds_alternative<SectionTask>(decoded));
    bytes.clear();
    const auto& output = std::get<SectionTask>(decoded);
    EXPECT_EQ(output.calculationId, task.calculationId);
    EXPECT_EQ(output.taskId, task.taskId);
    EXPECT_EQ(output.sectionIndex, task.sectionIndex);
    EXPECT_EQ(output.sourceRole, task.sourceRole);
    EXPECT_EQ(output.environment.soundSpeed.speedMps, task.environment.soundSpeed.speedMps);
    EXPECT_EQ(output.environment.bottomMaterials[0].densityGPerCm3, 1.8);
    ASSERT_EQ(output.environment.provenance.size(), 1U);
    EXPECT_EQ(output.environment.provenance[0].datasetId, "原始声速");
    EXPECT_TRUE(output.environment.provenance[0].observationsApplied);
    EXPECT_EQ(output.environment.warnings, task.environment.warnings);
    EXPECT_EQ(output.solver.verticalArray.phaseSign, -1);
}
TEST(SectionCodecTest, KeepsAllDoubleValuesAndActualAxesWithoutJsonConversion)
{
    const auto result = ExampleResult();
    const auto encoded = SectionCodec::EncodeResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto decoded = SectionCodec::DecodeResult(std::get<std::string>(encoded));
    ASSERT_TRUE(std::holds_alternative<SectionResult>(decoded));
    const auto& output = std::get<SectionResult>(decoded);
    EXPECT_EQ(output.tlDb, result.tlDb);
    EXPECT_EQ(output.rangeM, result.rangeM);
    EXPECT_EQ(output.depthM, result.depthM);
    EXPECT_EQ(output.sourceRole, SourceRole::kTransmit);
    EXPECT_DOUBLE_EQ(output.minTlDb, result.minTlDb);
    EXPECT_DOUBLE_EQ(output.displayMinTlDb, result.displayMinTlDb);
    EXPECT_EQ(output.warnings, result.warnings);
}
TEST(SectionCodecTest, RejectsUnknownVersionTruncationMissingFieldsAndEnum)
{
    const auto encoded = SectionCodec::EncodeTask(ExampleTask());
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& bytes = std::get<std::string>(encoded);
    v1::SectionTask wire;
    ASSERT_TRUE(wire.ParseFromString(bytes));
    wire.set_protocol_version(99);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(wire.SerializeAsString())));
    wire.set_protocol_version(1);
    wire.mutable_solver()->set_beam_type(99);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(wire.SerializeAsString())));
    wire.clear_environment();
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(wire.SerializeAsString())));
    EXPECT_TRUE(
        std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(bytes.substr(0, bytes.size() - 1))));
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask({})));
}
TEST(SectionCodecTest, RejectsIncorrectDimensionsStatisticsControlsAndOversizedFrame)
{
    auto task = ExampleTask();
    task.environment.soundSpeed.speedMps.pop_back();
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeTask(task)));
    task = ExampleTask();
    task.grid.rangeCount = kMaxSectionGridCells + 1;
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeTask(task)));
    task = ExampleTask();
    task.taskId = std::string("a\0b", 3);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeTask(task)));
    auto result = ExampleResult();
    result.minTlDb = 54.0;
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeResult(result)));
    result = ExampleResult();
    result.tlDb[1] = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeResult(result)));
    const std::string tooLarge(kMaxSectionMessageBytes + 1, 'x');
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(tooLarge)));
}
TEST(SectionCodecTest, RejectsExcessiveAndMalformedWarningsOnBothBusinessFrames)
{
    auto task = ExampleTask();
    task.environment.warnings.assign(17, "超限告警");
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeTask(task)));
    auto result = ExampleResult();
    result.warnings = {std::string(257, 'x')};
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeResult(result)));
    const auto encoded = SectionCodec::EncodeResult(ExampleResult());
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    v1::SectionResult wire;
    ASSERT_TRUE(wire.ParseFromString(std::get<std::string>(encoded)));
    wire.add_warnings("非法\n换行");
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(wire.SerializeAsString())));
}
}  // namespace

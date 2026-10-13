#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <variant>

#include <gtest/gtest.h>

#include "acoustic_protocol/AcousticProtocol.h"
#include "acoustic_v2.pb.h"
#include "support/acoustic/AllocationTracker.h"

namespace dcp::acoustic {
namespace {
SectionTask ExampleTask()
{
    SectionTask task;
    task.key = {0, 0, SourceRole::kSingle};
    task.preparation = {{{"sound", "sound_speed", "frozen-file", 2, true}}, "prepared.physics", {"实际准备告警"}};
    task.input.frequency = std::nextafter(1000.123456789, 2000.0);
    task.input.sourceDepth = 30.0;
    task.input.grid = {0.0, 567.0, 3, 0.0, 1000.0, 2};
    task.input.solver.settings.rayCount = 64;
    task.input.solver.settings.step = 17.5;
    task.input.solver.settings.boxRange = 600.0;
    task.input.solver.settings.boxDepth = 1000.0;
    task.input.medium.soundSpeed = {{}, {0.0, 1000.0}, {1500.000001, 1480.123456789}};
    task.input.medium.bathymetry = {{}, {1000.0}};
    task.input.medium.bottomMaterials = {{1600.123456789, 0.8, 0.0, 0.0, 1.8}};
    return task;
}

SectionResult ExampleResult()
{
    const auto task = ExampleTask();
    SectionResult result;
    result.key = task.key;
    result.source = {task.input.frequency, task.input.sourceDepth, std::nullopt};
    result.effectiveSolver = task.input.solver.settings;
    result.field.data = SoundField{
        {{0.0, 283.5, 567.0}, {0.0, 100.0}}, {std::nextafter(55.123456789, 60.0), 70.0, 80.0, 60.0, 55.0, 100.0}
    };
    result.field.statistics = {55.0, 0.0};
    result.preparation = task.preparation;
    return result;
}

void AppendVarint(std::string& output, std::uint64_t value)
{
    while (value >= 128) {
        output.push_back(static_cast<char>((value & 127U) | 128U));
        value >>= 7U;
    }
    output.push_back(static_cast<char>(value));
}

void AppendUInt(std::string& output, unsigned number, std::uint64_t value)
{
    AppendVarint(output, static_cast<std::uint64_t>(number) << 3U);
    AppendVarint(output, value);
}

void AppendBytes(std::string& output, unsigned number, std::string_view value)
{
    AppendVarint(output, (static_cast<std::uint64_t>(number) << 3U) | 2U);
    AppendVarint(output, value.size());
    output.append(value);
}

std::string Wrap(unsigned body, std::string_view bytes)
{
    std::string output;
    AppendUInt(output, 1, 2);
    AppendBytes(output, body, bytes);
    return output;
}

v2::AcousticPayload WireTask()
{
    v2::AcousticPayload wire;
    const auto encoded = SectionCodec::EncodeTask(ExampleTask());
    if (std::holds_alternative<std::string>(encoded)) {
        wire.ParseFromString(std::get<std::string>(encoded));
    }
    return wire;
}

TEST(SectionCodecTest, OwnsV2RoundTripAndExplicitZeroKeyWithoutGeneratedTypes)
{
    const auto task = ExampleTask();
    auto encoded = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    auto& bytes = std::get<std::string>(encoded);
    v2::AcousticPayload wire;
    ASSERT_TRUE(wire.ParseFromString(bytes));
    EXPECT_EQ(wire.version(), 2U);
    ASSERT_TRUE(wire.has_section_task());
    EXPECT_TRUE(wire.section_task().key().has_case_index());
    EXPECT_TRUE(wire.section_task().key().has_direction_index());
    EXPECT_EQ(wire.section_task().key().case_index(), 0U);
    EXPECT_EQ(wire.section_task().input().source().frequency(), task.input.frequency);
    auto decoded = SectionCodec::DecodeTask(bytes);
    ASSERT_TRUE(std::holds_alternative<SectionTask>(decoded));
    bytes.clear();
    const auto& value = std::get<SectionTask>(decoded);
    EXPECT_EQ(value.key, task.key);
    EXPECT_EQ(value.input.solver.settings, task.input.solver.settings);
    EXPECT_EQ(value.input.medium.soundSpeed.speed, task.input.medium.soundSpeed.speed);
    EXPECT_DOUBLE_EQ(
        value.input.medium.bottomMaterials.front().compressionalSpeed,
        task.input.medium.bottomMaterials.front().compressionalSpeed
    );
    EXPECT_EQ(value.preparation, task.preparation);
}

TEST(SectionCodecTest, PreservesFiniteNonpositiveTwoDimensionalSoundBeforeOrAfterGrid)
{
    auto task = ExampleTask();
    task.input.medium.soundSpeed.range = {0.0, 567.0};
    task.input.medium.soundSpeed.speed = {-1.0, -0.0, 1500.0, 1480.0};
    const auto encoded = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& bytes = std::get<std::string>(encoded);
    DecodeOptions options;
    options.receivedCapacity = bytes.capacity() + 1;
    const auto decoded = SectionCodec::DecodeTask(bytes, options);
    ASSERT_TRUE(std::holds_alternative<SectionTask>(decoded));
    EXPECT_EQ(std::get<SectionTask>(decoded).input.medium.soundSpeed.speed, task.input.medium.soundSpeed.speed);
    EXPECT_TRUE(std::signbit(std::get<SectionTask>(decoded).input.medium.soundSpeed.speed[1]));

    // protobuf 不承诺字段顺序；真实速度数组先到达也必须按后续网格识别二维来源。
    v2::AcousticPayload wire;
    ASSERT_TRUE(wire.ParseFromString(bytes));
    auto& wireTask = *wire.mutable_section_task();
    auto& input = *wireTask.mutable_input();
    auto& medium = *input.mutable_medium();
    auto& sound = *medium.mutable_sound_speed();
    const auto grid = sound.grid().SerializeAsString();
    sound.clear_grid();
    auto soundBytes = sound.SerializeAsString();
    AppendBytes(soundBytes, 1, grid);
    medium.clear_sound_speed();
    auto mediumBytes = medium.SerializeAsString();
    AppendBytes(mediumBytes, 1, soundBytes);
    input.clear_medium();
    auto inputBytes = input.SerializeAsString();
    AppendBytes(inputBytes, 2, mediumBytes);
    wireTask.clear_input();
    auto taskBytes = wireTask.SerializeAsString();
    AppendBytes(taskBytes, 2, inputBytes);
    const auto reordered = Wrap(10, taskBytes);
    options.receivedCapacity = reordered.capacity() + 1;
    const auto reorderedValue = SectionCodec::DecodeTask(reordered, options);
    ASSERT_TRUE(std::holds_alternative<SectionTask>(reorderedValue));
    EXPECT_EQ(std::get<SectionTask>(reorderedValue).input.medium.soundSpeed.speed, task.input.medium.soundSpeed.speed);
    EXPECT_TRUE(std::signbit(std::get<SectionTask>(reorderedValue).input.medium.soundSpeed.speed[1]));
}

TEST(SectionCodecTest, RejectsNonpositiveOneDimensionalAndNonfiniteSoundBeforeArrayAllocation)
{
    for (const bool twoDimensional : {false, true}) {
        for (const double invalid :
             {0.0, -1.0, std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity()}) {
            if (twoDimensional && std::isfinite(invalid)) {
                continue;
            }
            auto task = ExampleTask();
            auto wire = WireTask();
            auto& sound = *wire.mutable_section_task()->mutable_input()->mutable_medium()->mutable_sound_speed();
            if (twoDimensional) {
                task.input.medium.soundSpeed.range = {0.0, 567.0};
                task.input.medium.soundSpeed.speed = {1500.0, 1480.0, 1500.0, 1480.0};
                sound.mutable_grid()->add_ranges(0.0);
                sound.mutable_grid()->add_ranges(567.0);
                sound.add_speed(1500.0);
                sound.add_speed(1480.0);
            }
            task.input.medium.soundSpeed.speed[0] = invalid;
            EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeTask(task)));
            sound.set_speed(0, invalid);
            const auto bytes = wire.SerializeAsString();
            DecodeOptions options;
            options.receivedCapacity = bytes.capacity() + 1;
            std::variant<SectionTask, SectionCodecFailure> decoded;
            test_support::AllocationStats allocations;
            {
                test_support::AllocationScope scope;
                decoded = SectionCodec::DecodeTask(bytes, options);
                allocations = scope.Stats();
            }
            const auto* failure = std::get_if<SectionCodecFailure>(&decoded);
            if (!failure) {
                FAIL() << "非法声速没有在解码边界失败";
                return;
            }
            EXPECT_EQ(failure->code, CodecFailureCode::kInvalidPayload);
            EXPECT_TRUE(allocations.complete);
            EXPECT_LT(allocations.peakSize, 8192U);
        }
    }
}

TEST(SectionCodecTest, SendsOnlyActualArrayAndMapsEighteenAttenuationChoicesExplicitly)
{
    auto task = ExampleTask();
    task.input.solver.verticalArray.enabled = true;
    task.input.solver.verticalArray.elementCount = 17;
    task.input.solver.verticalArray.elementSpacing = 2.54;
    task.input.solver.verticalArray.actual = {{20.0, 30.0, 40.0}, 12.3, false, 1};
    const AttenuationUnit units[] = {AttenuationUnit::kDbPerWavelength, AttenuationUnit::kDbPerMeterKilohertz,
                                     AttenuationUnit::kParameterLoss,   AttenuationUnit::kDbPerMeter,
                                     AttenuationUnit::kNepersPerMeter,  AttenuationUnit::kQualityFactor};
    const v2::AttenuationUnit expected[] = {
        v2::ATTENUATION_UNIT_DB_PER_WAVELENGTH, v2::ATTENUATION_UNIT_DB_PER_LENGTH_FREQUENCY,
        v2::ATTENUATION_UNIT_PARAMETERS_LOSS,   v2::ATTENUATION_UNIT_DB_PER_LENGTH,
        v2::ATTENUATION_UNIT_NEPERS_PER_LENGTH, v2::ATTENUATION_UNIT_QUALITY_FACTOR
    };
    for (std::size_t index = 0; index < 6; ++index) {
        for (const auto model : {AbsorptionModel::kNone, AbsorptionModel::kThorp, AbsorptionModel::kFrancoisGarrison}) {
            task.input.solver.attenuationUnit = units[index];
            task.input.solver.absorptionModel = model;
            const auto encoded = SectionCodec::EncodeTask(task);
            ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
            v2::AcousticPayload wire;
            ASSERT_TRUE(wire.ParseFromString(std::get<std::string>(encoded)));
            EXPECT_EQ(wire.section_task().input().medium().attenuation().unit(), expected[index]);
            EXPECT_EQ(wire.section_task().input().source().array().element_depths_size(), 3);
            const auto decoded = SectionCodec::DecodeTask(std::get<std::string>(encoded));
            ASSERT_TRUE(std::holds_alternative<SectionTask>(decoded));
            const auto& input = std::get<SectionTask>(decoded).input;
            EXPECT_EQ(input.solver.attenuationUnit, units[index]);
            EXPECT_EQ(input.solver.absorptionModel, model);
            EXPECT_EQ(input.solver.verticalArray.actual, task.input.solver.verticalArray.actual);
            EXPECT_EQ(input.solver.verticalArray.elementCount, 0U);
        }
    }
}

TEST(SectionCodecTest, KeepsDoubleBitsStatisticsPresenceAndReturnedArrayLifetimes)
{
    auto result = ExampleResult();
    if (!result.field.data) {
        FAIL() << "示例断面缺少声场";
        return;
    }
    auto& expectedData = *result.field.data;
    expectedData.grid.ranges = {-0.0, std::numeric_limits<double>::denorm_min(), std::numeric_limits<double>::max()};
    expectedData.loss = {
        -0.0,
        std::numeric_limits<double>::denorm_min(),
        -std::numeric_limits<double>::denorm_min(),
        std::nextafter(1.0, 2.0),
        std::numeric_limits<double>::max(),
        -std::numeric_limits<double>::max()
    };
    result.field.statistics.minimum = -std::numeric_limits<double>::max();
    auto encoded = SectionCodec::EncodeResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    auto decoded = SectionCodec::DecodeResult(std::get<std::string>(encoded));
    ASSERT_TRUE(std::holds_alternative<SectionResult>(decoded));
    std::get<std::string>(encoded).clear();
    const auto& value = std::get<SectionResult>(decoded);
    if (!value.field.data) {
        FAIL() << "解码断面缺少声场";
        return;
    }
    const auto& actualData = *value.field.data;
    EXPECT_EQ(actualData.loss, expectedData.loss);
    EXPECT_TRUE(std::signbit(actualData.grid.ranges.front()));
    EXPECT_TRUE(std::signbit(actualData.loss.front()));
    if (!value.field.statistics.displayThreshold) {
        FAIL() << "解码断面缺少显示阈值";
        return;
    }
    const auto displayThreshold = *value.field.statistics.displayThreshold;
    EXPECT_DOUBLE_EQ(displayThreshold, 0.0);
}

TEST(SectionCodecTest, RejectsV1UnknownVersionWrongBodyTruncationAndMissingZeroPresence)
{
    auto wire = WireTask();
    wire.set_version(1);
    const auto wrongVersion = SectionCodec::DecodeTask(wire.SerializeAsString());
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(wrongVersion));
    const auto* wrongVersionFailure = std::get_if<SectionCodecFailure>(&wrongVersion);
    if (!wrongVersionFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(wrongVersionFailure->code, CodecFailureCode::kInvalidPayload);
    wire = WireTask();
    wire.mutable_section_task()->mutable_key()->clear_case_index();
    const auto missingKey = SectionCodec::DecodeTask(wire.SerializeAsString());
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(missingKey));
    const auto* missingKeyFailure = std::get_if<SectionCodecFailure>(&missingKey);
    if (!missingKeyFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(missingKeyFailure->code, CodecFailureCode::kInvalidPayload);
    const auto bytes = std::get<std::string>(SectionCodec::EncodeResult(ExampleResult()));
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(bytes)));
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(bytes.substr(0, bytes.size() - 1)
    )));
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask({})));
}

TEST(SectionCodecTest, RejectsKnownWrongWireTypeDuplicateRequiredAndOneofBeforeAllocation)
{
    ASSERT_TRUE(std::holds_alternative<SectionTask>(
        SectionCodec::DecodeTask(std::get<std::string>(SectionCodec::EncodeTask(ExampleTask())))
    ));
    std::string wrong;
    AppendBytes(wrong, 1, "2");
    auto wire = WireTask();
    const auto body = wire.section_task().SerializeAsString();
    AppendBytes(wrong, 10, body);
    auto duplicate = std::get<std::string>(SectionCodec::EncodeTask(ExampleTask()));
    AppendUInt(duplicate, 1, 2);
    auto both = std::get<std::string>(SectionCodec::EncodeTask(ExampleTask()));
    AppendBytes(both, 11, body);
    for (const auto& bytes : {wrong, duplicate, both}) {
        test_support::AllocationScope scope;
        const auto decoded = SectionCodec::DecodeTask(bytes);
        const auto stats = scope.Stats();
        EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(decoded));
        EXPECT_TRUE(stats.complete);
        EXPECT_LT(stats.peakSize, 65536U);
    }
    auto key = wire.section_task().key().SerializeAsString();
    AppendUInt(key, 1, 0);
    wire.mutable_section_task()->clear_key();
    auto nested = wire.section_task().SerializeAsString();
    AppendBytes(nested, 1, key);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(Wrap(10, nested))));
}

TEST(SectionCodecTest, RejectsMalformedEnumBoolHalfSpaceShapeAndNonFiniteValues)
{
    auto wire = WireTask();
    wire.mutable_section_task()->mutable_input()->mutable_solver()->set_field_mode(v2::FIELD_MODE_UNSPECIFIED);
    const auto invalidEnum = SectionCodec::DecodeTask(wire.SerializeAsString());
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(invalidEnum));
    const auto* invalidEnumFailure = std::get_if<SectionCodecFailure>(&invalidEnum);
    if (!invalidEnumFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(invalidEnumFailure->code, CodecFailureCode::kInvalidPayload);
    wire = WireTask();
    wire.mutable_section_task()->mutable_input()->mutable_medium()->mutable_boundaries()->set_half_space_depth(999);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(wire.SerializeAsString())));
    wire = WireTask();
    wire.mutable_section_task()->mutable_input()->mutable_medium()->mutable_sound_speed()->add_speed(1500);
    const auto invalidShape = SectionCodec::DecodeTask(wire.SerializeAsString());
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(invalidShape));
    const auto* invalidShapeFailure = std::get_if<SectionCodecFailure>(&invalidShape);
    if (!invalidShapeFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(invalidShapeFailure->code, CodecFailureCode::kInvalidPayload);
    wire = WireTask();
    auto* unknownBeam = wire.mutable_section_task()->mutable_input()->mutable_solver()->mutable_beam();
    const auto* typeField = unknownBeam->GetDescriptor()->FindFieldByName("type");
    ASSERT_NE(typeField, nullptr);
    unknownBeam->GetReflection()->SetEnumValue(unknownBeam, typeField, 99);
    const auto unknownBeamValue = SectionCodec::DecodeTask(wire.SerializeAsString());
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(unknownBeamValue));
    const auto* unknownBeamValueFailure = std::get_if<SectionCodecFailure>(&unknownBeamValue);
    if (!unknownBeamValueFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(unknownBeamValueFailure->code, CodecFailureCode::kInvalidPayload);
    auto task = ExampleTask();
    task.preparation.warnings = {std::string("\xff", 1)};
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeTask(task)));
    wire = WireTask();
    auto* solver = wire.mutable_section_task()->mutable_input()->mutable_solver();
    solver->mutable_beam()->clear_shift();
    auto beam = solver->beam().SerializeAsString();
    AppendUInt(beam, 4, 2);
    solver->clear_beam();
    auto encodedSolver = solver->SerializeAsString();
    AppendBytes(encodedSolver, 2, beam);
    wire.mutable_section_task()->mutable_input()->clear_solver();
    auto input = wire.section_task().input().SerializeAsString();
    AppendBytes(input, 4, encodedSolver);
    wire.mutable_section_task()->clear_input();
    auto body = wire.section_task().SerializeAsString();
    AppendBytes(body, 2, input);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(Wrap(10, body))));
    auto result = ExampleResult();
    result.field.statistics.minimum = 56;
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeResult(result)));
    result = ExampleResult();
    if (!result.field.data) {
        FAIL() << "示例断面缺少待破坏声场";
        return;
    }
    auto& invalidData = *result.field.data;
    invalidData.loss[1] = std::numeric_limits<double>::quiet_NaN();
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::EncodeResult(result)));
}

TEST(SectionCodecTest, AcceptsBoundedUnknownFieldsAndRejectsUnknownFloodOrVarintOverflow)
{
    auto bytes = std::get<std::string>(SectionCodec::EncodeTask(ExampleTask()));
    AppendBytes(bytes, 300, std::string(1024, 'q'));
    EXPECT_TRUE(std::holds_alternative<SectionTask>(SectionCodec::DecodeTask(bytes)));
    for (std::size_t index = 0; index < 1024; ++index) {
        AppendUInt(bytes, 301, 0);
    }
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(bytes)));
    const std::string overflow("\x08\xff\xff\xff\xff\xff\xff\xff\xff\xff\x02", 11);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(overflow)));
    bytes = std::get<std::string>(SectionCodec::EncodeTask(ExampleTask()));
    bytes.append("\0", 1);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(bytes)));
}

TEST(SectionCodecTest, RejectsCumulativePackedAndUnpackedAxisExcessBeforeArrayAllocation)
{
    ASSERT_TRUE(std::holds_alternative<SectionTask>(
        SectionCodec::DecodeTask(std::get<std::string>(SectionCodec::EncodeTask(ExampleTask())))
    ));
    auto wire = WireTask();
    auto* grid = wire.mutable_section_task()->mutable_input()->mutable_medium()->mutable_sound_speed()->mutable_grid();
    grid->clear_depths();
    for (std::size_t index = 0; index < 65536; ++index) {
        grid->add_depths(static_cast<double>(index));
    }
    auto encodedGrid = grid->SerializeAsString();
    encodedGrid.push_back(static_cast<char>((2U << 3U) | 1U));
    const double last = 65536.0;
    std::uint64_t bits;
    std::memcpy(&bits, &last, sizeof(bits));
    for (unsigned byte = 0; byte < 8; ++byte) {
        encodedGrid.push_back(static_cast<char>(bits >> (byte * 8U)));
    }
    auto* sound = wire.mutable_section_task()->mutable_input()->mutable_medium()->mutable_sound_speed();
    sound->clear_grid();
    auto encodedSound = sound->SerializeAsString();
    AppendBytes(encodedSound, 1, encodedGrid);
    auto* medium = wire.mutable_section_task()->mutable_input()->mutable_medium();
    medium->clear_sound_speed();
    auto encodedMedium = medium->SerializeAsString();
    AppendBytes(encodedMedium, 1, encodedSound);
    auto* input = wire.mutable_section_task()->mutable_input();
    input->clear_medium();
    auto encodedInput = input->SerializeAsString();
    AppendBytes(encodedInput, 2, encodedMedium);
    wire.mutable_section_task()->clear_input();
    auto encodedTask = wire.section_task().SerializeAsString();
    AppendBytes(encodedTask, 2, encodedInput);
    const auto frame = Wrap(10, encodedTask);
    test_support::AllocationScope scope;
    const auto result = SectionCodec::DecodeTask(frame);
    const auto stats = scope.Stats();
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(result));
    EXPECT_TRUE(stats.complete);
    EXPECT_LT(stats.peakSize, 65536U);
}

TEST(SectionCodecTest, ChecksExactPublicationBudgetAndReceiveBufferInPeakBeforeAllocation)
{
    const auto task = ExampleTask();
    const auto bytes = std::get<std::string>(SectionCodec::EncodeTask(task));
    EXPECT_TRUE(std::holds_alternative<std::string>(SectionCodec::EncodeTask(task, bytes.size())));
    const auto smallTaskFrame = SectionCodec::EncodeTask(task, bytes.size() - 1);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(smallTaskFrame));
    const auto* smallTaskFrameFailure = std::get_if<SectionCodecFailure>(&smallTaskFrame);
    if (!smallTaskFrameFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(smallTaskFrameFailure->code, CodecFailureCode::kCapacity);
    DecodeOptions insufficient;
    insufficient.memoryLimit = bytes.size();
    const auto smallWorkBudget = SectionCodec::DecodeTask(bytes, insufficient);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(smallWorkBudget));
    const auto* smallWorkBudgetFailure = std::get_if<SectionCodecFailure>(&smallWorkBudget);
    if (!smallWorkBudgetFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(smallWorkBudgetFailure->code, CodecFailureCode::kCapacity);
    auto receiveBuffer = bytes;
    receiveBuffer.reserve(2 * 1024 * 1024);
    DecodeOptions retained;
    retained.memoryLimit = 65536;
    retained.receivedCapacity = receiveBuffer.capacity() + 1;
    const auto retainedBuffer = SectionCodec::DecodeTask(receiveBuffer, retained);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(retainedBuffer));
    const auto* retainedBufferFailure = std::get_if<SectionCodecFailure>(&retainedBuffer);
    if (!retainedBufferFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(retainedBufferFailure->code, CodecFailureCode::kCapacity);
    retained.memoryLimit = kMaxSectionDecodePeakBytes;
    EXPECT_TRUE(std::holds_alternative<SectionTask>(SectionCodec::DecodeTask(receiveBuffer, retained)));
    retained.receivedCapacity = bytes.size() - 1;
    const auto underreportedBuffer = SectionCodec::DecodeTask(receiveBuffer, retained);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(underreportedBuffer));
    const auto* underreportedBufferFailure = std::get_if<SectionCodecFailure>(&underreportedBuffer);
    if (!underreportedBufferFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(underreportedBufferFailure->code, CodecFailureCode::kCapacity);
    const auto result = ExampleResult();
    const auto encoded = std::get<std::string>(SectionCodec::EncodeResult(result));
    EXPECT_TRUE(std::holds_alternative<std::string>(SectionCodec::EncodeResult(result, encoded.size())));
    const auto smallResultFrame = SectionCodec::EncodeResult(result, encoded.size() - 1);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(smallResultFrame));
    const auto* smallResultFrameFailure = std::get_if<SectionCodecFailure>(&smallResultFrame);
    if (!smallResultFrameFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(smallResultFrameFailure->code, CodecFailureCode::kCapacity);
}

TEST(SectionCodecTest, EncodesAndDecodesLargeLossWithoutSecondWholeProtobufArray)
{
    auto result = ExampleResult();
    if (!result.field.data) {
        FAIL() << "示例断面缺少声场";
        return;
    }
    auto& data = *result.field.data;
    data.grid.ranges.resize(1024);
    data.grid.depths.resize(1024);
    for (std::size_t index = 0; index < 1024; ++index) {
        data.grid.ranges[index] = static_cast<double>(index);
        data.grid.depths[index] = static_cast<double>(index);
    }
    data.loss.assign(1024 * 1024, 72.123456789);
    result.field.statistics.minimum = 72.123456789;
    std::variant<std::string, SectionCodecFailure> encoded;
    test_support::AllocationStats encoding;
    {
        test_support::AllocationScope scope;
        encoded = SectionCodec::EncodeResult(result);
        encoding = scope.Stats();
    }
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& bytes = std::get<std::string>(encoded);
    EXPECT_TRUE(encoding.complete);
    EXPECT_LT(encoding.peakSize, bytes.size() + 128 * 1024);
    std::variant<SectionResult, SectionCodecFailure> decoded;
    test_support::AllocationStats decoding;
    {
        test_support::AllocationScope scope;
        decoded = SectionCodec::DecodeResult(bytes);
        decoding = scope.Stats();
    }
    ASSERT_TRUE(std::holds_alternative<SectionResult>(decoded));
    EXPECT_TRUE(decoding.complete);
    EXPECT_LT(decoding.peakSize, data.loss.size() * sizeof(double) + 256 * 1024);
    const auto& actualField = std::get<SectionResult>(decoded).field;
    if (!actualField.data) {
        FAIL() << "解码大声场缺少矩阵";
        return;
    }
    const auto& actualData = *actualField.data;
    EXPECT_EQ(actualData.loss, data.loss);
}

TEST(SectionCodecTest, AcceptsExactCellCapacityAndRejectsAdditionalActualRow)
{
    auto result = ExampleResult();
    if (!result.field.data) {
        FAIL() << "示例断面缺少声场";
        return;
    }
    auto& data = *result.field.data;
    data.grid.ranges.resize(4096);
    data.grid.depths.resize(512);
    for (std::size_t index = 0; index < data.grid.ranges.size(); ++index) {
        data.grid.ranges[index] = static_cast<double>(index);
    }
    for (std::size_t index = 0; index < data.grid.depths.size(); ++index) {
        data.grid.depths[index] = static_cast<double>(index);
    }
    data.loss.assign(2 * 1024 * 1024, 55.0);
    EXPECT_TRUE(std::holds_alternative<std::string>(SectionCodec::EncodeResult(result)));
    data.grid.depths.push_back(512.0);
    data.loss.resize(4096 * 513, 55.0);
    const auto additionalRow = SectionCodec::EncodeResult(result);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(additionalRow));
    const auto* additionalRowFailure = std::get_if<SectionCodecFailure>(&additionalRow);
    if (!additionalRowFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(additionalRowFailure->code, CodecFailureCode::kCapacity);
}
}  // namespace
}  // namespace dcp::acoustic

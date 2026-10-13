#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>

#include "acoustic_protocol/AcousticProtocol.h"
#include "acoustic_v2.pb.h"
#include "support/acoustic/AllocationTracker.h"

namespace dcp::acoustic {
namespace {
CalculationResult ExampleResult()
{
    CalculationResult result;
    result.calculationId = "root.1";
    CaseResult item;
    item.index = 0;
    item.parameters = {{0.0, 0.0}, 1000.0, 30.0, 40.0, 0, 0};
    item.outcome = CaseOutcome::kCalculated;
    for (std::size_t index = 0; index < 2; ++index) {
        DirectionResult direction;
        direction.index = index;
        direction.direction = 350.0;
        direction.field.data = SoundField{
            {{0.0, 283.5, 567.0}, {0.0, 100.0}}, {std::nextafter(55.123456789, 60.0), 70.0, 80.0, 60.0, 55.0, 100.0}
        };
        direction.field.statistics = {55.0, 0.0};
        direction.sources = {
            {SourceRole::kSingle,
             {1000.0, 30.0, std::nullopt},
             SolverSettings{},
             {0.0, 567.0, 3, 0.0, 100.0, 2},
             {55.0, 0.0}}
        };
        direction.preparation = {{{"sound", "sound_speed", "frozen-file", 2, true}}, "prepared.physics", {"准备告警"}};
        item.directions.push_back(std::move(direction));
        result.executions.push_back(
            {{0, index, SourceRole::kSingle},
             {"dcp.acoustic", "6.0.0", std::string(64, 'a')},
             "solve_section",
             "instance." + std::to_string(index)}
        );
    }
    result.cases.push_back(std::move(item));
    CaseResult skipped;
    skipped.index = 1;
    skipped.parameters = {{0.0, 0.0}, 2000.0, 30.0, 40.0, 99, -1};
    skipped.outcome = CaseOutcome::kNotCalculated;
    for (std::size_t index = 0; index < 2; ++index) {
        DirectionResult direction;
        direction.index = index;
        direction.direction = index == 0 ? 350.0 : -10.0;
        direction.field.statistics.displayThreshold = index == 0 ? 160.0 : 0.0;
        skipped.directions.push_back(std::move(direction));
    }

    result.cases.push_back(std::move(skipped));
    CaseResult local;
    local.index = 2;
    local.parameters = {{0.0, 0.0}, 3000.0, 30.0, 5000.0, 0, 0};
    local.outcome = CaseOutcome::kCalculated;
    DirectionResult fill;
    fill.index = 0;
    fill.direction = -10.0;
    fill.field.data = SoundField{{{0.0, 10.0}, {0.0, 10.0}}, {160.0, 160.0, 160.0, 160.0}};
    fill.field.statistics = {160.0, 100.0};
    fill.sources = {
        {SourceRole::kSingle, {3000.0, 5000.0, std::nullopt}, std::nullopt, {0.0, 10.0, 2, 0.0, 10.0, 2}, {160.0, 100.0}
        }
    };
    local.directions.push_back(std::move(fill));
    result.cases.push_back(std::move(local));
    return result;
}

TEST(CalculationCodecTest, RoundTripsCasesRepeatedDirectionsLocalSourcesAndActualReceipts)
{
    const auto result = ExampleResult();
    auto encoded = EncodeCalculationResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    v2::AcousticPayload wire;
    ASSERT_TRUE(wire.ParseFromString(std::get<std::string>(encoded)));
    ASSERT_TRUE(wire.has_calculation_result());
    const auto& body = wire.calculation_result();
    ASSERT_EQ(body.cases_size(), 3);
    EXPECT_TRUE(body.cases(0).has_index());
    EXPECT_TRUE(body.cases(0).parameters().position().has_longitude());
    EXPECT_DOUBLE_EQ(body.cases(0).parameters().position().longitude(), 0.0);
    EXPECT_EQ(body.cases(1).parameters().cal_type(), 99);
    EXPECT_EQ(body.cases(1).parameters().ac_type(), -1);
    EXPECT_EQ(body.cases(0).directions(0).direction(), body.cases(0).directions(1).direction());
    EXPECT_FALSE(body.cases(2).directions(0).sources(0).has_effective_solver());
    ASSERT_EQ(body.executions_size(), 2);
    auto decoded = DecodeCalculationResult(std::get<std::string>(encoded));
    ASSERT_TRUE(std::holds_alternative<CalculationResult>(decoded));
    std::get<std::string>(encoded).clear();
    const auto& value = std::get<CalculationResult>(decoded);
    EXPECT_EQ(value.calculationId, result.calculationId);
    ASSERT_EQ(value.cases.size(), 3U);
    const auto& actualField = value.cases[0].directions[1].field;
    const auto& expectedField = result.cases[0].directions[1].field;
    if (!actualField.data || !expectedField.data) {
        FAIL() << "工况往返缺少实际声场";
        return;
    }
    const auto& actualData = *actualField.data;
    const auto& expectedData = *expectedField.data;
    EXPECT_EQ(actualData.loss, expectedData.loss);
    ASSERT_EQ(value.cases[1].directions.size(), 2U);
    for (std::size_t index = 0; index < value.cases[1].directions.size(); ++index) {
        const auto& direction = value.cases[1].directions[index];
        EXPECT_EQ(direction.index, index);
        EXPECT_EQ(direction.direction, result.cases[1].directions[index].direction);
        EXPECT_FALSE(direction.field.data);
        EXPECT_FALSE(direction.field.statistics.minimum);
        EXPECT_EQ(direction.field.statistics.displayThreshold, index == 0 ? 160.0 : 0.0);
        EXPECT_TRUE(direction.sources.empty());
    }
    EXPECT_FALSE(value.cases[2].directions[0].sources[0].effectiveSolver);
    EXPECT_EQ(value.executions[1].key, result.executions[1].key);
    EXPECT_EQ(value.executions[1].pluginInstanceId, "instance.1");
}

TEST(CalculationCodecTest, KeepsCroppedEmptyDepthGridAndMissingMinimumWithoutInventingData)
{
    auto result = ExampleResult();
    auto& field = result.cases[0].directions[0].field;
    if (!field.data) {
        FAIL() << "示例工况缺少可裁剪声场";
        return;
    }
    auto& croppedData = *field.data;
    croppedData.grid.depths.clear();
    croppedData.loss.clear();
    field.statistics.minimum.reset();
    const auto encoded = EncodeCalculationResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto decoded = DecodeCalculationResult(std::get<std::string>(encoded));
    ASSERT_TRUE(std::holds_alternative<CalculationResult>(decoded));
    const auto& actual = std::get<CalculationResult>(decoded).cases[0].directions[0].field;
    if (!actual.data) {
        FAIL() << "裁剪后解码工况缺少网格对象";
        return;
    }
    const auto& actualData = *actual.data;
    EXPECT_EQ(actualData.grid.ranges.size(), 3U);
    EXPECT_TRUE(actualData.grid.depths.empty());
    EXPECT_TRUE(actualData.loss.empty());
    EXPECT_FALSE(actual.statistics.minimum);
    EXPECT_EQ(actual.statistics.displayThreshold, 0.0);
}

TEST(CalculationCodecTest, RejectsMissingDuplicateOrLocalFakeReceiptAndOutOfOrderIndexes)
{
    auto result = ExampleResult();
    result.executions.pop_back();
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    result.executions.push_back(result.executions.front());
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    result.executions.push_back(
        {{2, 0, SourceRole::kSingle}, {"dcp.acoustic", "6.0.0", std::string(64, 'a')}, "solve_section", "fake.local"}
    );
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    result.cases[0].directions[1].index = 0;
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    result.cases[0].index.reset();
    const auto missingCaseKey = EncodeCalculationResult(result);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(missingCaseKey));
    const auto* missingCaseKeyFailure = std::get_if<CalculationCodecFailure>(&missingCaseKey);
    if (!missingCaseKeyFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(missingCaseKeyFailure->code, CodecFailureCode::kInvalidPayload);
}

TEST(CalculationCodecTest, RejectsOutcomeShapeStatisticsAndMissingExplicitZeroParameters)
{
    auto result = ExampleResult();
    result.cases[0].outcome = CaseOutcome::kNotCalculated;
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    {
        auto& field = result.cases[0].directions[0].field;
        if (!field.data) {
            FAIL() << "示例工况缺少待破坏声场";
            return;
        }
        auto& invalidData = *field.data;
        invalidData.loss.pop_back();
    }
    const auto invalidShape = EncodeCalculationResult(result);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(invalidShape));
    const auto* invalidShapeFailure = std::get_if<CalculationCodecFailure>(&invalidShape);
    if (!invalidShapeFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(invalidShapeFailure->code, CodecFailureCode::kInvalidPayload);
    result = ExampleResult();
    result.cases[0].directions[0].field.statistics.minimum = 54;
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    result.cases[0].parameters.calType.reset();
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    const auto bytes = std::get<std::string>(EncodeCalculationResult(result));
    v2::AcousticPayload wire;
    ASSERT_TRUE(wire.ParseFromString(bytes));
    wire.mutable_calculation_result()->mutable_cases(0)->mutable_parameters()->mutable_position()->clear_longitude();
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(DecodeCalculationResult(wire.SerializeAsString())));
}

TEST(CalculationCodecTest, RejectsVersionWrongBodyAndExactPublicationOrDecodePeakExcess)
{
    const auto result = ExampleResult();
    const auto bytes = std::get<std::string>(EncodeCalculationResult(result));
    EXPECT_TRUE(std::holds_alternative<std::string>(EncodeCalculationResult(result, bytes.size())));
    const auto smallFrame = EncodeCalculationResult(result, bytes.size() - 1);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(smallFrame));
    const auto* smallFrameFailure = std::get_if<CalculationCodecFailure>(&smallFrame);
    if (!smallFrameFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(smallFrameFailure->code, CodecFailureCode::kCapacity);
    DecodeOptions insufficient;
    insufficient.memoryLimit = bytes.size();
    const auto smallWorkBudget = DecodeCalculationResult(bytes, insufficient);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(smallWorkBudget));
    const auto* smallWorkBudgetFailure = std::get_if<CalculationCodecFailure>(&smallWorkBudget);
    if (!smallWorkBudgetFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(smallWorkBudgetFailure->code, CodecFailureCode::kCapacity);
    auto receiveBuffer = bytes;
    receiveBuffer.reserve(2 * 1024 * 1024);
    insufficient.receivedCapacity = receiveBuffer.capacity() + 1;
    insufficient.memoryLimit = 65536;
    const auto retainedBuffer = DecodeCalculationResult(receiveBuffer, insufficient);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(retainedBuffer));
    const auto* retainedBufferFailure = std::get_if<CalculationCodecFailure>(&retainedBuffer);
    if (!retainedBufferFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(retainedBufferFailure->code, CodecFailureCode::kCapacity);
    v2::AcousticPayload wire;
    ASSERT_TRUE(wire.ParseFromString(bytes));
    wire.set_version(1);
    const auto wrongVersion = DecodeCalculationResult(wire.SerializeAsString());
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(wrongVersion));
    const auto* wrongVersionFailure = std::get_if<CalculationCodecFailure>(&wrongVersion);
    if (!wrongVersionFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(wrongVersionFailure->code, CodecFailureCode::kInvalidPayload);
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeResult(bytes)));
    EXPECT_TRUE(
        std::holds_alternative<CalculationCodecFailure>(DecodeCalculationResult(bytes.substr(0, bytes.size() - 1)))
    );
}

TEST(CalculationCodecTest, AcceptsExactPhysicalCellLimitAndRejectsExtraRow)
{
    auto result = ExampleResult();
    auto& field = result.cases[0].directions[0].field;
    if (!field.data) {
        FAIL() << "示例工况缺少声场";
        return;
    }
    auto& data = *field.data;
    data.grid.ranges.resize(4096);
    data.grid.depths.resize(512);
    for (std::size_t index = 0; index < data.grid.ranges.size(); ++index) {
        data.grid.ranges[index] = static_cast<double>(index);
    }
    for (std::size_t index = 0; index < data.grid.depths.size(); ++index) {
        data.grid.depths[index] = static_cast<double>(index);
    }
    data.loss.assign(2 * 1024 * 1024, 55.0);
    EXPECT_TRUE(std::holds_alternative<std::string>(EncodeCalculationResult(result)));
    data.grid.depths.push_back(512.0);
    data.loss.resize(4096 * 513, 55.0);
    const auto additionalRow = EncodeCalculationResult(result);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(additionalRow));
    const auto* additionalRowFailure = std::get_if<CalculationCodecFailure>(&additionalRow);
    if (!additionalRowFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(additionalRowFailure->code, CodecFailureCode::kCapacity);
}

TEST(CalculationCodecTest, SeparatesExactFrameLimitFromExplicitWorkAndRetainedReceiveCapacity)
{
    auto bytes = std::get<std::string>(EncodeCalculationResult(ExampleResult()));
    bytes.reserve(2 * 1024 * 1024);
    DecodeOptions options;
    options.frameLimit = bytes.size();
    options.receivedCapacity = bytes.capacity() + 1;
    options.memoryLimit = options.receivedCapacity + 65536;
    EXPECT_TRUE(std::holds_alternative<CalculationResult>(DecodeCalculationResult(bytes, options)));
    --options.frameLimit;
    const auto smallReceiveFrame = DecodeCalculationResult(bytes, options);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(smallReceiveFrame));
    const auto* smallReceiveFrameFailure = std::get_if<CalculationCodecFailure>(&smallReceiveFrame);
    if (!smallReceiveFrameFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(smallReceiveFrameFailure->code, CodecFailureCode::kCapacity);
    options.frameLimit = bytes.size();
    options.memoryLimit = options.receivedCapacity + sizeof(CalculationResult);
    const auto smallOwnedBudget = DecodeCalculationResult(bytes, options);
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(smallOwnedBudget));
    const auto* smallOwnedBudgetFailure = std::get_if<CalculationCodecFailure>(&smallOwnedBudget);
    if (!smallOwnedBudgetFailure) {
        FAIL() << "失败结果没有返回 codec 错误";
        return;
    }
    EXPECT_EQ(smallOwnedBudgetFailure->code, CodecFailureCode::kCapacity);
}

TEST(CalculationCodecTest, ChecksWarningsAndActualDirectionMetadataBeforePublication)
{
    auto result = ExampleResult();
    result.cases[0].directions[0].preparation.warnings.assign(129, "多余告警");
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
    result = ExampleResult();
    result.cases[0].directions[0].preparation.warnings.assign(32, std::string(1024, 'x'));
    EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(EncodeCalculationResult(result)));
}

TEST(CalculationCodecTest, LargeLossUsesOneEncodedBodyAndOneOwnedDecodedArray)
{
    auto result = ExampleResult();
    auto& field = result.cases[0].directions[0].field;
    if (!field.data) {
        FAIL() << "示例工况缺少声场";
        return;
    }
    auto& data = *field.data;
    data.grid.ranges.resize(1024);
    data.grid.depths.resize(1024);
    for (std::size_t index = 0; index < 1024; ++index) {
        data.grid.ranges[index] = static_cast<double>(index);
        data.grid.depths[index] = static_cast<double>(index);
    }
    data.loss.assign(1024 * 1024, 72.123456789);
    result.cases[0].directions[0].field.statistics.minimum = 72.123456789;
    std::variant<std::string, CalculationCodecFailure> encoded;
    test_support::AllocationStats encodeStats;
    {
        test_support::AllocationScope scope;
        encoded = EncodeCalculationResult(result);
        encodeStats = scope.Stats();
    }
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& bytes = std::get<std::string>(encoded);
    EXPECT_TRUE(encodeStats.complete);
    EXPECT_LT(encodeStats.peakSize, bytes.size() + 128 * 1024);
    // 描述符初始化在被测接收阶段之前完成；不把进程级 schema 缓存算成请求泄漏。
    ASSERT_TRUE(std::holds_alternative<CalculationResult>(
        DecodeCalculationResult(std::get<std::string>(EncodeCalculationResult(ExampleResult())))
    ));
    std::variant<CalculationResult, CalculationCodecFailure> decoded;
    test_support::AllocationStats decodeStats;
    {
        test_support::AllocationScope scope;
        decoded = DecodeCalculationResult(bytes);
        decodeStats = scope.Stats();
    }
    ASSERT_TRUE(std::holds_alternative<CalculationResult>(decoded));
    EXPECT_TRUE(decodeStats.complete);
    EXPECT_LT(decodeStats.peakSize, data.loss.size() * sizeof(double) + 512 * 1024);
    const auto& actualField = std::get<CalculationResult>(decoded).cases[0].directions[0].field;
    if (!actualField.data) {
        FAIL() << "解码大工况声场缺少矩阵";
        return;
    }
    const auto& actualData = *actualField.data;
    EXPECT_EQ(actualData.loss, data.loss);
}
TEST(CalculationCodecTest, NotCalculatedRoundTripKeepsOrderedDirectionMetadataAndRejectsInventedField)
{
    auto sample = ExampleResult();
    CalculationResult result;
    result.calculationId = "root.not-calculated";
    result.cases.push_back(std::move(sample.cases[1]));
    result.cases.front().index = 0;
    const auto encoded = EncodeCalculationResult(result);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    const auto& bytes = std::get<std::string>(encoded);
    DecodeOptions options;
    options.receivedCapacity = bytes.capacity() + 1;
    const auto decoded = DecodeCalculationResult(bytes, options);
    ASSERT_TRUE(std::holds_alternative<CalculationResult>(decoded));
    const auto& actual = std::get<CalculationResult>(decoded);
    ASSERT_EQ(actual.cases.size(), 1U);
    EXPECT_EQ(actual.cases.front().index, 0U);
    EXPECT_EQ(actual.cases.front().outcome, CaseOutcome::kNotCalculated);
    ASSERT_EQ(actual.cases.front().directions.size(), 2U);
    for (std::size_t index = 0; index < actual.cases.front().directions.size(); ++index) {
        const auto& direction = actual.cases.front().directions[index];
        EXPECT_EQ(direction.index, index);
        EXPECT_EQ(direction.direction, result.cases.front().directions[index].direction);
        EXPECT_FALSE(direction.field.data);
        EXPECT_FALSE(direction.field.statistics.minimum);
        EXPECT_EQ(direction.field.statistics.displayThreshold, index == 0 ? 160.0 : 0.0);
        EXPECT_TRUE(direction.sources.empty());
    }
    EXPECT_TRUE(actual.executions.empty());
    const std::vector<std::function<void(CalculationResult&)>> corruptions{
        [](auto& value) { value.cases.front().directions.clear(); },
        [](auto& value) { value.cases.front().directions[0].index.reset(); },
        [](auto& value) { value.cases.front().directions[1].index = 0; },
        [](auto& value) {
            value.cases.front().directions[0].field.data = SoundField{{{0.0, 10.0}, {0.0}}, {160.0, 160.0}};
        },
        [](auto& value) { value.cases.front().directions[0].field.statistics.minimum = 160.0; },
        [](auto& value) { value.cases.front().directions[0].field.statistics.displayThreshold = 0.0; },
        [](auto& value) { value.cases.front().directions[1].field.statistics.displayThreshold = 160.0; },
        [](auto& value) { value.cases.front().directions[0].field.statistics.displayThreshold.reset(); },
        [](auto& value) {
            value.cases.front().directions[0].sources.push_back(
                {SourceRole::kSingle,
                 {2000.0, 40.0, std::nullopt},
                 std::nullopt,
                 {0.0, 10.0, 2, 0.0, 10.0, 2},
                 {160.0, 160.0}}
            );
        },
        [](auto& value) {
            value.executions.push_back(
                {{0, 0, SourceRole::kSingle},
                 {"dcp.acoustic", "6.0.0", std::string(64, 'a')},
                 "solve_section",
                 "fake.not-calculated"}
            );
        }
    };
    for (const auto& corrupt : corruptions) {
        auto invalid = result;
        corrupt(invalid);
        const auto rejected = EncodeCalculationResult(invalid);
        EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(rejected));
        const auto* failure = std::get_if<CalculationCodecFailure>(&rejected);
        if (!failure) {
            FAIL() << "未计算工况非法字段没有返回 codec 错误";
            return;
        }
        EXPECT_EQ(failure->code, CodecFailureCode::kInvalidPayload);
    }
    const std::vector<std::function<void(v2::AcousticPayload&)>> wireCorruptions{
        [](auto& wire) { wire.mutable_calculation_result()->mutable_cases(0)->clear_directions(); },
        [](auto& wire) {
            wire.mutable_calculation_result()
                ->mutable_cases(0)
                ->mutable_directions(0)
                ->mutable_field()
                ->mutable_statistics()
                ->clear_display_threshold();
        },
        [](auto& wire) {
            wire.mutable_calculation_result()
                ->mutable_cases(0)
                ->mutable_directions(0)
                ->mutable_field()
                ->mutable_statistics()
                ->set_display_threshold(0.0);
        },
        [](auto& wire) {
            wire.mutable_calculation_result()->mutable_cases(0)->set_outcome(v2::CASE_OUTCOME_CALCULATED);
        }
    };
    for (const auto& corrupt : wireCorruptions) {
        v2::AcousticPayload wire;
        ASSERT_TRUE(wire.ParseFromString(bytes));
        corrupt(wire);
        const auto malformed = wire.SerializeAsString();
        DecodeOptions invalidOptions;
        invalidOptions.receivedCapacity = malformed.capacity() + 1;
        const auto rejected = DecodeCalculationResult(malformed, invalidOptions);
        EXPECT_TRUE(std::holds_alternative<CalculationCodecFailure>(rejected));
        const auto* failure = std::get_if<CalculationCodecFailure>(&rejected);
        if (!failure) {
            FAIL() << "未计算工况非法线上字段没有返回 codec 错误";
            return;
        }
        EXPECT_EQ(failure->code, CodecFailureCode::kInvalidPayload);
    }
}

}  // namespace
}  // namespace dcp::acoustic

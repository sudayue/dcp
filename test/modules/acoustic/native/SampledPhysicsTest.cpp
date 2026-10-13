#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "acoustic/Acoustic.h"
#include "acoustic_protocol/AcousticProtocol.h"
#include "acoustic_v2.pb.h"
#include "environment/Environment.h"

namespace dcp::acoustic {
namespace {
PreparedSection Prepare(double originWaterDepth = 1000.0, double sourceDepth = 50.0)
{
    environment::EnvironmentSection sample;
    sample.soundSpeed = {
        {0.0, 1097.48148148148}, {0.0, 500.0}, {1500.12345678, 1510.23456789, 1501.33333333, 1511.44444444}
    };
    sample.validSoundDepthCounts = {2, 2};
    sample.bathymetry = {{0.0, 1097.48148148148}, {originWaterDepth, 1000.0}};
    sample.materials = {sample.bathymetry.range, {1600.0f, 1601.0f}, {0.41405f, 0.41415f}, {1.7305f, 1.7315f}};
    SectionPreparationParameters parameters;
    parameters.frequency = 1000.0;
    parameters.sourceDepths = {sourceDepth};
    parameters.maxRange = 2000.0;
    parameters.rangeStep = 100.0;
    parameters.depthStep = 10.0;
    parameters.solver.settings.rayCount = 91;
    parameters.solver.settings.minLaunchAngle = -29.9;
    parameters.solver.settings.maxLaunchAngle = 29.9;
    parameters.bottomRange = sample.materials.range;
    for (std::size_t i = 0; i < 2; ++i) {
        parameters.bottomMaterials.push_back(
            {sample.materials.compressionalSpeed[i], sample.materials.attenuation[i], 0.0, 0.0,
             sample.materials.density[i]}
        );
    }
    auto result = PrepareSection(std::move(sample), std::move(parameters), {});
    if (const auto* failure = std::get_if<PreparationFailure>(&result)) {
        throw std::runtime_error(failure->message);
    }
    return std::get<PreparedSection>(std::move(result));
}
SectionInput Roundtrip(const PreparedSection& prepared)
{
    SectionTask task{{0, 0, SourceRole::kSingle}, prepared.input, prepared.preparation};
    auto encoded = SectionCodec::EncodeTask(task);
    if (const auto* failure = std::get_if<SectionCodecFailure>(&encoded)) {
        throw std::runtime_error(failure->message);
    }
    const auto& bytes = std::get<std::string>(encoded);
    DecodeOptions decodeOptions;
    decodeOptions.receivedCapacity = bytes.capacity() + 1;
    auto decoded = SectionCodec::DecodeTask(bytes, decodeOptions);
    if (const auto* failure = std::get_if<SectionCodecFailure>(&decoded)) {
        throw std::runtime_error(failure->message);
    }
    return std::get<SectionTask>(std::move(decoded)).input;
}
void CheckZeroOriginField(double sourceDepth)
{
    const double originWaterDepth = 0.0;
    const auto prepared = Prepare(originWaterDepth, sourceDepth);
    ASSERT_DOUBLE_EQ(prepared.input.medium.bathymetry.waterDepth.front(), 0.0);
    ASSERT_EQ(prepared.input.grid.depthCount, 101U);
    EXPECT_DOUBLE_EQ(prepared.input.grid.endDepth, 1000.0);
    auto input = Roundtrip(prepared);
    EXPECT_DOUBLE_EQ(input.sourceDepth, sourceDepth);
    EXPECT_DOUBLE_EQ(input.medium.bathymetry.waterDepth.front(), 0.0);
    EXPECT_TRUE(std::all_of(
        input.medium.soundSpeed.speed.begin(), input.medium.soundSpeed.speed.end(),
        [](double value) { return std::isfinite(value); }
    ));
    auto checked = InputContract::Check(input);
    if (const auto* failure = std::get_if<InputFailure>(&checked)) {
        FAIL() << "零水深起点物理校验失败 message=" << failure->message;
    }
    ASSERT_TRUE(std::holds_alternative<InputContract>(checked));
    auto solved = TlSolver::Solve(std::move(input));
    if (const auto* failure = std::get_if<SolverFailure>(&solved)) {
        FAIL() << "零水深起点实际求解失败 code=" << static_cast<int>(failure->code) << " message=" << failure->message;
    }
    ASSERT_TRUE(std::holds_alternative<SectionField>(solved));
    const auto& field = std::get<SectionField>(solved);
    ASSERT_EQ(field.depth.size(), 101U);
    ASSERT_EQ(field.range.size(), 21U);
    EXPECT_DOUBLE_EQ(field.depth.front(), 0.0);
    EXPECT_DOUBLE_EQ(field.depth[1], 10.0);
    EXPECT_DOUBLE_EQ(field.depth.back(), 1000.0);
    EXPECT_DOUBLE_EQ(field.range.front(), 0.0);
    EXPECT_DOUBLE_EQ(field.range[1], 100.0);
    EXPECT_DOUBLE_EQ(field.range.back(), 2000.0);
    ASSERT_EQ(field.tl.size(), 2121U);
    EXPECT_TRUE(std::all_of(field.tl.begin(), field.tl.end(), [](double value) { return value == 160.0; }));
    EXPECT_DOUBLE_EQ(field.minTl, 160.0);
    EXPECT_DOUBLE_EQ(field.displayMinTl, 100.0);
}
TEST(SampledPhysicsTest, ZeroWaterDepthOriginWithSurfaceSourceKeepsCalculatedGrid)
{
    CheckZeroOriginField(0.0);
}
TEST(SampledPhysicsTest, ZeroWaterDepthOriginWithNegativeSourceKeepsCalculatedGrid)
{
    CheckZeroOriginField(-1.0);
}
TEST(SampledPhysicsTest, ActualWireUsesPhysicalSixDecimalsAndSafeOriginalTail)
{
    const auto input = Roundtrip(Prepare());
    EXPECT_EQ(input.medium.soundSpeed.range, (std::vector<double>{-20000000.0, 0.0, 1097.481481}));
    EXPECT_EQ(input.medium.soundSpeed.speed[0], 1500.123457);
    EXPECT_EQ(input.medium.soundSpeed.speed[2], 1510.234568);
    EXPECT_EQ(input.medium.bottomMaterials[0].compressionalAttenuation, 0.41405);
    EXPECT_EQ(input.medium.bottomMaterials[0].density, 1.7305);
    EXPECT_EQ(input.solver.settings.boxDepth, 1000.0);
    EXPECT_EQ(input.grid.endDepth, 1000.0);
    EXPECT_EQ(input.medium.soundSpeed.depth.back(), 500.0);
    EXPECT_LT(input.medium.bathymetry.range.back(), input.grid.endRange);
    EXPECT_TRUE(std::holds_alternative<InputContract>(InputContract::Check(input)));
    auto solved = TlSolver::Solve(input);
    if (const auto* failure = std::get_if<SolverFailure>(&solved)) {
        FAIL() << "实际求解失败 code=" << static_cast<int>(failure->code) << " message=" << failure->message;
    }
    ASSERT_TRUE(std::holds_alternative<SectionField>(solved));
    EXPECT_EQ(std::get<SectionField>(solved).depth.size(), 101U);
}
TEST(SampledPhysicsTest, EachFinalRoleInstallsOwnArrayWithoutCopyingEnvironment)
{
    auto prepared = Prepare();
    const auto* storage = prepared.input.medium.soundSpeed.speed.data();
    VerticalArrayParameters array;
    array.enabled = true;
    array.elementCount = 18;
    array.actual.steeringAngle = 10.12345678;
    auto receive = PrepareSource(prepared, 50.12345678, array);
    auto transmit = PrepareSource(std::move(prepared), 30.7654321, array);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(receive));
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(transmit));
    EXPECT_EQ(std::get<PreparedSection>(transmit).input.medium.soundSpeed.speed.data(), storage);
    const auto rx = Roundtrip(std::get<PreparedSection>(receive));
    const auto tx = Roundtrip(std::get<PreparedSection>(transmit));
    EXPECT_EQ(rx.sourceDepth, 50.123457);
    EXPECT_EQ(tx.sourceDepth, 30.765432);
    EXPECT_EQ(tx.solver.settings.fieldMode, FieldMode::kCoherent);
    EXPECT_EQ(tx.solver.verticalArray.actual.steeringAngle, 10.123457);
    ASSERT_EQ(rx.solver.verticalArray.actual.elementDepths.size(), 18U);
    ASSERT_EQ(tx.solver.verticalArray.actual.elementDepths.size(), 18U);
    for (std::size_t i = 0; i < 18; ++i) {
        EXPECT_EQ(
            rx.solver.verticalArray.actual.elementDepths[i], InputContract::SourceElementDepth(rx.sourceDepth, array, i)
        );
        EXPECT_EQ(
            tx.solver.verticalArray.actual.elementDepths[i], InputContract::SourceElementDepth(tx.sourceDepth, array, i)
        );
    }
    EXPECT_NE(rx.solver.verticalArray.actual.elementDepths, tx.solver.verticalArray.actual.elementDepths);
}
TEST(SampledPhysicsTest, OriginalSourceAndArrayBoundaryRemainCalculatedInputs)
{
    const auto prepared = Prepare();
    for (double depth : {-1.0, 0.0, 1000.0}) {
        auto installed = PrepareSource(prepared, depth, {});
        ASSERT_TRUE(std::holds_alternative<PreparedSection>(installed));
        EXPECT_TRUE(
            std::holds_alternative<InputContract>(InputContract::Check(Roundtrip(std::get<PreparedSection>(installed))))
        );
    }
    VerticalArrayParameters array;
    array.enabled = true;
    array.elementCount = 18;
    auto installed = PrepareSource(prepared, 2.0, array);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(installed));
    EXPECT_LT(Roundtrip(std::get<PreparedSection>(installed)).solver.verticalArray.actual.elementDepths.front(), 0.0);
}
TEST(SampledPhysicsTest, SourceOnOrOutsideBoundaryKeepsCalculatedGridAndOriginalZeroPressureStatistics)
{
    const auto prepared = Prepare();
    SolverControl control;
    control.maxThreads = 1;
    for (const double depth : {-1.0, 0.0, 1000.0}) {
        SCOPED_TRACE("sourceDepth=" + std::to_string(depth));
        auto installed = PrepareSource(prepared, depth, {});
        ASSERT_TRUE(std::holds_alternative<PreparedSection>(installed));
        auto solved = TlSolver::Solve(Roundtrip(std::get<PreparedSection>(installed)), control);
        if (const auto* failure = std::get_if<SolverFailure>(&solved)) {
            FAIL() << "边界声源实际求解失败 code=" << static_cast<int>(failure->code)
                   << " message=" << failure->message;
        }
        ASSERT_TRUE(std::holds_alternative<SectionField>(solved));
        const auto& field = std::get<SectionField>(solved);
        EXPECT_EQ(field.depth.size(), 101U);
        EXPECT_EQ(field.range.size(), 21U);
        ASSERT_EQ(field.tl.size(), 2121U);
        EXPECT_TRUE(std::all_of(field.tl.begin(), field.tl.end(), [](double value) { return value == 160.0; }));
        EXPECT_DOUBLE_EQ(field.minTl, 160.0);
        EXPECT_DOUBLE_EQ(field.displayMinTl, 100.0);
    }
}
TEST(SampledPhysicsTest, ArrayElementsOutsideSurfaceDoNotDiscardValidElements)
{
    VerticalArrayParameters array;
    array.enabled = true;
    array.elementCount = 18;
    auto installed = PrepareSource(Prepare(), 2.0, array);
    ASSERT_TRUE(std::holds_alternative<PreparedSection>(installed));
    auto input = Roundtrip(std::get<PreparedSection>(installed));
    ASSERT_LT(input.solver.verticalArray.actual.elementDepths.front(), 0.0);
    ASSERT_GT(input.solver.verticalArray.actual.elementDepths.back(), 0.0);
    // 缩短观察距离和传播步数，仅验证越界声线退出不会丢弃有效阵元的贡献。
    input.grid.endRange = 100.0;
    input.grid.rangeCount = 11;
    input.solver.settings.boxRange = 1100.0;
    input.solver.settings.step = 50.0;
    SolverControl control;
    control.maxThreads = 1;
    auto solved = TlSolver::Solve(input, control);
    if (const auto* failure = std::get_if<SolverFailure>(&solved)) {
        FAIL() << "跨海面阵列实际求解失败 code=" << static_cast<int>(failure->code) << " message=" << failure->message;
    }
    ASSERT_TRUE(std::holds_alternative<SectionField>(solved));
    const auto& field = std::get<SectionField>(solved);
    EXPECT_EQ(field.depth.size(), 101U);
    EXPECT_EQ(field.range.size(), 11U);
    ASSERT_EQ(field.tl.size(), 1111U);
    EXPECT_TRUE(std::all_of(field.tl.begin(), field.tl.end(), [](double value) { return std::isfinite(value); }));
    EXPECT_LT(field.minTl, 160.0);
}
TEST(SampledPhysicsTest, EighteenUnitAndModelSelectionsSurviveActualWire)
{
    const auto prepared = Prepare();
    constexpr std::array kUnits{AttenuationUnit::kDbPerWavelength, AttenuationUnit::kDbPerMeterKilohertz,
                                AttenuationUnit::kParameterLoss,   AttenuationUnit::kDbPerMeter,
                                AttenuationUnit::kNepersPerMeter,  AttenuationUnit::kQualityFactor};
    constexpr std::array kModels{AbsorptionModel::kNone, AbsorptionModel::kThorp, AbsorptionModel::kFrancoisGarrison};
    for (const auto unit : kUnits) {
        for (const auto model : kModels) {
            auto selection = prepared;
            selection.input.solver.attenuationUnit = unit;
            selection.input.solver.absorptionModel = model;
            const auto decoded = Roundtrip(selection);
            EXPECT_EQ(decoded.solver.attenuationUnit, unit);
            EXPECT_EQ(decoded.solver.absorptionModel, model);
        }
    }
    SectionTask task{{0, 0, SourceRole::kSingle}, prepared.input, prepared.preparation};
    auto encoded = SectionCodec::EncodeTask(task);
    ASSERT_TRUE(std::holds_alternative<std::string>(encoded));
    v2::AcousticPayload message;
    ASSERT_TRUE(message.ParseFromString(std::get<std::string>(encoded)));
    auto* attenuation = message.mutable_section_task()->mutable_input()->mutable_medium()->mutable_attenuation();
    attenuation->GetReflection()->SetEnumValue(attenuation, attenuation->GetDescriptor()->FindFieldByName("unit"), 7);
    const auto invalidBytes = message.SerializeAsString();
    DecodeOptions invalidOptions;
    invalidOptions.receivedCapacity = invalidBytes.capacity() + 1;
    EXPECT_TRUE(std::holds_alternative<SectionCodecFailure>(SectionCodec::DecodeTask(invalidBytes, invalidOptions)));
    auto invalid = prepared;
    invalid.input.medium.soundSpeed.speed.pop_back();
    EXPECT_TRUE(std::holds_alternative<InputFailure>(InputContract::Check(invalid.input)));
}
}  // namespace
}  // namespace dcp::acoustic

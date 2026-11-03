#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "AcousticExecutor.h"
#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"
#include "AcousticResultSerialization.h"
#include "FastAcousticInternal.h"
#include "ThreadPool.h"
#include "bhc_interface.h"

namespace {
namespace codec = dcp::fast_acoustic_result;
using codec::ResultKind;
using codec::ResultStatus;
using dcp::execution_contract::ExecutionCode;
using dcp::fast_acoustic_plugin::AcousticExecutionOptions;
using dcp::fast_acoustic_plugin::AcousticExecutor;

nlohmann::json Input(const std::string& mode)
{
    std::ifstream stream(DCP_FASTAF_FIXTURE_PATH);
    auto input = nlohmann::json::parse(stream);
    input["RunType"] = mode;
    input["NumThreads"] = 1;
    input["Angles"] = {{"Start", -45}, {"End", 45}, {"NumRays", 9}};
    input["RecvDepth"] = {{"Start", 50}, {"End", 50}, {"NRz", 1}};
    input["RecvRange"] = {{"Start", 300}, {"End", 300}, {"NRr", 1}};
    input["SSP"]["Dim1"]["C"] = {1500.0, 1500.0, 1500.0};
    return input;
}

std::string Solve(nlohmann::json input, AcousticExecutor& executor)
{
    auto result = executor.Execute(std::move(input), {});
    if (!result.outcome.IsSucceeded()) {
        throw std::runtime_error(result.outcome.message);
    }
    return std::move(result.outcome).TakeResultData();
}

constexpr std::uint32_t kNoSelection = std::numeric_limits<std::uint32_t>::max();
codec::ResultPartView Part(
    const codec::ResultView& result, ResultKind kind, std::uint32_t frequency = kNoSelection,
    std::uint32_t source = kNoSelection
)
{
    const auto* found = result.Find(kind);
    if (!found)
        throw std::runtime_error("测试缺少结果");
    auto part = *found;
    if (part.status != ResultStatus::kAvailable)
        return part;
    if (kind == ResultKind::kSourceFields && source != kNoSelection) {
        const auto cells = static_cast<std::size_t>(result.context.depthCount) * result.context.rangeCount;
        const auto f = frequency == kNoSelection ? 0 : frequency;
        part.values = part.values.substr((f * part.sourceCount + source) * cells * 8, cells * 8);
        part.count = cells;
    }
    if (kind == ResultKind::kArrayWeights) {
        std::size_t offset = 5;
        const auto selected = frequency == kNoSelection ? 0 : frequency;
        for (std::uint32_t f = 0; f <= selected; ++f) {
            const auto count = codec::ReadScalar<std::uint32_t>(part.body, offset);
            offset += 4;
            part.values = part.body.substr(offset, count * codec::kArrayWeightBytes);
            part.count = count;
            offset += part.values.size();
        }
    }
    if (kind == ResultKind::kTl || kind == ResultKind::kSourceFields || kind == ResultKind::kArrayField ||
        kind == ResultKind::kBroadbandIntensity || kind == ResultKind::kArrayWeights)
        part.body = part.values;
    return part;
}
std::uint32_t EndAt(const codec::ResultPartView& part, std::size_t group)
{
    return codec::ReadScalar<std::uint32_t>(part.ends, group * 4);
}
void RunNative(const nlohmann::json& input, bhc_interface& original)
{
    original.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    original.from_json_value(input);
    original.setNumThreads(1);
    original.run();
}

void ExpectRayPoint(const codec::RayPointRecord& actual, const Ray2DPoint& expected)
{
    EXPECT_EQ(actual.numTopBnc, expected.NumTopBnc);
    EXPECT_EQ(actual.numBotBnc, expected.NumBotBnc);
    EXPECT_DOUBLE_EQ(actual.xR, expected.x.x());
    EXPECT_DOUBLE_EQ(actual.xZ, expected.x.y());
    EXPECT_DOUBLE_EQ(actual.tR, expected.t.x());
    EXPECT_DOUBLE_EQ(actual.tZ, expected.t.y());
    EXPECT_DOUBLE_EQ(actual.pR, expected.p.x());
    EXPECT_DOUBLE_EQ(actual.pZ, expected.p.y());
    EXPECT_DOUBLE_EQ(actual.qR, expected.q.x());
    EXPECT_DOUBLE_EQ(actual.qZ, expected.q.y());
    EXPECT_DOUBLE_EQ(actual.c, expected.c);
    EXPECT_DOUBLE_EQ(actual.amp, expected.Amp);
    EXPECT_DOUBLE_EQ(actual.phase, expected.Phase);
    EXPECT_DOUBLE_EQ(actual.tauReal, expected.tau.real());
    EXPECT_DOUBLE_EQ(actual.tauImag, expected.tau.imag());
}

TEST(FastAcousticFullResult, AllElevenBinaryResultsRespectTheExactByteBudget)
{
    ThreadPool pool(1);
    std::vector<nlohmann::json> cases;
    for (const auto* mode :
         {"Coherent", "Incoherent", "SemiCoherent", "CoherentReverb", "IncoherentReverb", "SemiCoherentReverb", "Ray",
          "LightRay", "ReverbRay", "HfmReverb", "Arrivals", "EigenRay", "EigenArrivals"})
        cases.push_back(Input(mode));
    auto wide = Input("Coherent");
    wide["freq"] = {1000, 1200};
    wide["FrequencyWeights"] = {1, 3};
    cases.push_back(wide);
    wide["TxVerticalArray"] = {{"Enable", true}, {"ElementDepths", {45, 55}}};
    cases.push_back(wide);
    auto singleArray = Input("Coherent");
    singleArray["TxVerticalArray"] = {{"Enable", true}, {"ElementDepths", {45, 55}}};
    cases.push_back(singleArray);
    std::set<ResultKind> seen;
    for (auto input : cases) {
        auto context = codec::ReadRequestContext(input);
        context.parts.clear();
        input["ResultParts"] = nlohmann::json::array();
        for (unsigned id = 1; id <= 11; ++id) {
            const auto kind = static_cast<ResultKind>(id);
            if (codec::SupportsResult(context.mode, context.frequencyCount, kind)) {
                context.parts.push_back(kind);
                input["ResultParts"].push_back(codec::KindName(kind));
                seen.insert(kind);
            }
        }
        SCOPED_TRACE(input.dump());
        bhc_interface native(pool);
        native.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
        native.from_json_value(input);
        native.getParams().legacyRayCollisionOutput =
            std::ranges::find(context.parts, ResultKind::kCollisions) != context.parts.end();
        native.setNumThreads(1);
        native.run();
        std::optional<FastAcousticLocalResult> tl;
        if (std::ranges::find(context.parts, ResultKind::kTl) != context.parts.end())
            tl = CalculateFastAcousticTl(native);
        AcousticExecutionOptions options;
        const auto bytes =
            dcp::fast_acoustic_plugin::EncodeAcousticResult(native, context, tl ? &*tl : nullptr, options);
        options.maxResultBytes = bytes.size();
        EXPECT_EQ(
            dcp::fast_acoustic_plugin::EncodeAcousticResult(native, context, tl ? &*tl : nullptr, options), bytes
        );
        --options.maxResultBytes;
        EXPECT_THROW(
            dcp::fast_acoustic_plugin::EncodeAcousticResult(native, context, tl ? &*tl : nullptr, options),
            std::length_error
        );
        const auto decoded = codec::Decode(bytes, context);
        ASSERT_EQ(decoded.parts.size(), context.parts.size());
        for (std::size_t i = 0; i < context.parts.size(); ++i)
            EXPECT_EQ(decoded.parts[i].kind, context.parts[i]);
    }
    EXPECT_EQ(seen.size(), 11U);
}

TEST(FastAcousticFullResult, EveryModeReturnsOnlyItsPrimaryResultsByDefault)
{
    AcousticExecutor executor(1);
    const std::vector<std::pair<std::string, std::set<ResultKind>>> modes{
        {"Coherent", {ResultKind::kTl}},
        {"Incoherent", {ResultKind::kTl}},
        {"SemiCoherent", {ResultKind::kTl}},
        {"CoherentReverb", {ResultKind::kTl, ResultKind::kEvents}},
        {"IncoherentReverb", {ResultKind::kTl, ResultKind::kEvents}},
        {"SemiCoherentReverb", {ResultKind::kTl, ResultKind::kEvents}},
        {"Ray", {ResultKind::kRays}},
        {"LightRay", {ResultKind::kRays}},
        {"ReverbRay", {ResultKind::kEvents}},
        {"HfmReverb", {ResultKind::kEvents}},
        {"Arrivals", {ResultKind::kArrivals}},
        {"EigenRay", {ResultKind::kEigenRays}},
        {"EigenArrivals", {ResultKind::kArrivals, ResultKind::kEigenRays}}
    };
    for (const auto& [mode, expected] : modes) {
        SCOPED_TRACE(mode);
        const auto input = Input(mode);
        const auto bytes = Solve(input, executor);
        const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
        EXPECT_EQ(result.context.depthCount, 1U);
        EXPECT_EQ(result.context.rangeCount, 1U);
        std::set<ResultKind> actual;
        for (const auto& part : result.parts) {
            actual.insert(part.kind);
            EXPECT_EQ(part.status, ResultStatus::kAvailable);
        }
        EXPECT_EQ(actual, expected);
    }
    EXPECT_TRUE(executor.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
}

TEST(FastAcousticFullResult, RayIrregularCoordinatesKeepTheActualReceiverAxes)
{
    AcousticExecutor executor(1);
    auto input = Input("Ray");
    input["GridType"] = "Irregular";
    input["RecvDepth"] = {20.0, 50.0, 80.0};
    input["RecvRange"] = {100.0, 300.0, 500.0};
    input["ResultParts"] = {"rays", "coordinates"};
    ThreadPool pool(1);
    bhc_interface original(pool);
    RunNative(input, original);
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    EXPECT_EQ(result.context.depthCount, 3U);
    EXPECT_EQ(result.context.rangeCount, 3U);
    const auto& coordinates = Part(result, ResultKind::kCoordinates);
    EXPECT_EQ(codec::ReadScalar<std::uint32_t>(coordinates.body, 4), 3U);
    EXPECT_EQ(codec::ReadScalar<std::uint32_t>(coordinates.body, 8), 3U);
    std::size_t offset = 0;
    const auto checkAxis = [&](std::size_t index, const auto& expected) {
        ASSERT_EQ(coordinates.coordinateCounts[index], expected.size());
        for (std::size_t i = 0; i < static_cast<std::size_t>(expected.size()); ++i, offset += 8)
            EXPECT_DOUBLE_EQ(codec::ReadScalar<double>(coordinates.values, offset), expected[i]);
    };
    const auto& params = original.getParams_const();
    checkAxis(0, params.Pos->Sz);
    checkAxis(1, params.Pos->Rz);
    checkAxis(2, params.Pos->Rr);
    checkAxis(3, params.Angles->alpha);
    checkAxis(4, params.freqinfo->freqvec);
    checkAxis(5, params.freqinfo->weights);
    EXPECT_EQ(offset, coordinates.values.size());
    EXPECT_EQ(Part(result, ResultKind::kRays).status, ResultStatus::kAvailable);
}

TEST(FastAcousticFullResult, SourceAndArrayFieldsAndTlMatchIndependentNativeNumerics)
{
    AcousticExecutor executor(1);
    ThreadPool pool(1);
    for (const auto* mode : {"Coherent", "Incoherent", "SemiCoherent"}) {
        SCOPED_TRACE(mode);
        auto input = Input(mode);
        input["SrcDepth"] = {45.0, 55.0};
        input["TxVerticalArray"] = {{"Enable", true}, {"ElementDepths", {45.0, 55.0}}};
        input["ResultParts"] = {"tl", "source_fields", "array_field", "array_weights", "coordinates"};
        bhc_interface original(pool);
        RunNative(input, original);
        const auto expectedTl = CalculateFastAcousticTl(original);
        const auto& output = original.getOutput_const();
        const auto bytes = Solve(input, executor);
        const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
        EXPECT_EQ(Part(result, ResultKind::kSourceFields).sourceCount, 2U);
        const auto& tl = Part(result, ResultKind::kTl);
        EXPECT_EQ(tl.count, expectedTl.TLout.size());
        for (std::size_t i = 0; i < expectedTl.TLout.size(); ++i) {
            const auto actual = codec::ReadScalar<double>(tl.body, i * 8);
            EXPECT_EQ(std::bit_cast<std::uint64_t>(actual), std::bit_cast<std::uint64_t>(expectedTl.TLout[i]));
        }
        for (std::uint32_t source = 0; source < 2; ++source) {
            const auto& field = Part(result, ResultKind::kSourceFields, 0, source);
            EXPECT_FLOAT_EQ(codec::ReadScalar<float>(field.body, 0), output.u_AllSources[source].real());
            EXPECT_FLOAT_EQ(codec::ReadScalar<float>(field.body, 4), output.u_AllSources[source].imag());
        }
        const auto& field = Part(result, ResultKind::kArrayField);
        EXPECT_FLOAT_EQ(codec::ReadScalar<float>(field.body, 0), output.u_VerticalArray[0].real());
        EXPECT_FLOAT_EQ(codec::ReadScalar<float>(field.body, 4), output.u_VerticalArray[0].imag());
        const auto& weights = Part(result, ResultKind::kArrayWeights);
        ASSERT_EQ(weights.count, output.txArrayElements.size());
        for (std::size_t i = 0; i < output.txArrayElements.size(); ++i) {
            const auto actual = codec::ReadRecord<codec::ArrayWeightRecord>(weights.body, i * codec::kArrayWeightBytes);
            const auto& expected = output.txArrayElements[i];
            EXPECT_DOUBLE_EQ(actual.depth, expected.depth);
            EXPECT_DOUBLE_EQ(actual.amplitude, expected.amplitude);
            EXPECT_DOUBLE_EQ(actual.phaseRad, expected.phaseRad);
            EXPECT_DOUBLE_EQ(actual.soundSpeed, expected.soundSpeed);
            EXPECT_DOUBLE_EQ(actual.weightReal, expected.weight.real());
            EXPECT_DOUBLE_EQ(actual.weightImag, expected.weight.imag());
        }
        EXPECT_EQ(Part(result, ResultKind::kCoordinates).status, ResultStatus::kAvailable);
    }
}

TEST(FastAcousticFullResult, RayPointOrderAndComplexDelayMatchIndependentNativeStorage)
{
    AcousticExecutor executor(1);
    ThreadPool pool(1);
    const auto input = Input("Ray");
    bhc_interface original(pool);
    RunNative(input, original);
    const auto& info = original.getOutput_const().rayInfo;
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    const auto& part = Part(result, ResultKind::kRays);
    const auto rays = part.groupCount;
    ASSERT_EQ(rays, static_cast<std::uint32_t>(info.NRays));
    for (std::uint32_t ray = 0; ray < rays; ++ray) {
        const auto descriptor =
            codec::ReadRecord<codec::RayDescriptorRecord>(part.descriptors, ray * codec::kRayDescriptorBytes);
        EXPECT_EQ(descriptor.sourceIndex, 0);
        EXPECT_EQ(descriptor.angleIndex, static_cast<std::int32_t>(ray));
        EXPECT_DOUBLE_EQ(descriptor.launchAngleDeg, info.rayResult[ray].SrcDeclAngle);
        const auto begin = (ray == 0 ? 0U : EndAt(part, ray - 1));
        const auto end = EndAt(part, ray);
        ASSERT_EQ(end - begin, static_cast<std::uint64_t>(info.rayResult[ray].Nsteps));
        for (std::uint64_t point = begin; point < end; ++point) {
            const auto actual = codec::ReadRecord<codec::RayPointRecord>(part.values, point * codec::kRayPointBytes);
            const auto& expected = info.rayResult[ray].Ray[point - begin];
            ExpectRayPoint(actual, expected);
        }
    }
}

TEST(FastAcousticFullResult, ArrivalsRetainGroupingAndUndefinedAzimuth)
{
    AcousticExecutor executor(1);
    ThreadPool pool(1);
    const auto input = Input("Arrivals");
    bhc_interface original(pool);
    RunNative(input, original);
    const auto& info = original.getOutput_const().arrInfo;
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    const auto& part = Part(result, ResultKind::kArrivals);
    const auto groups = part.groupCount;
    const auto sources = part.sourceCount;
    ASSERT_EQ(groups, static_cast<std::uint32_t>(info.NArr.size()));
    ASSERT_EQ(sources, static_cast<std::uint32_t>(info.MaxNPerSource.size()));
    for (std::uint32_t group = 0; group < groups; ++group) {
        const auto begin = (group == 0 ? 0U : EndAt(part, group - 1));
        const auto end = EndAt(part, group);
        ASSERT_EQ(end - begin, static_cast<std::uint64_t>(info.NArr(group)));
        for (std::uint64_t i = begin; i < end; ++i) {
            const auto actual = codec::ReadRecord<codec::ArrivalRecord>(part.values, i * codec::kArrivalBytes);
            const auto& expected = info.Arr[group * info.MaxNArr + i - begin];
            EXPECT_EQ(actual.numTopBnc, expected.NTopBnc);
            EXPECT_EQ(actual.numBotBnc, expected.NBotBnc);
            EXPECT_FLOAT_EQ(actual.srcDeclAngle, expected.SrcDeclAngle);
            EXPECT_FLOAT_EQ(actual.rcvrDeclAngle, expected.RcvrDeclAngle);
            EXPECT_FLOAT_EQ(actual.amplitude, expected.A);
            EXPECT_FLOAT_EQ(actual.phase, expected.Phase);
            EXPECT_TRUE(std::isnan(actual.srcAzimAngle));
            EXPECT_TRUE(std::isnan(actual.rcvrAzimAngle));
            EXPECT_DOUBLE_EQ(actual.delayReal, expected.delay.real());
            EXPECT_DOUBLE_EQ(actual.delayImag, expected.delay.imag());
        }
    }
}

TEST(FastAcousticFullResult, HfmFileAndFixedEventsKeepNativeOrderAndSignedDynamics)
{
    const auto directory =
        std::filesystem::temp_directory_path() /
        ("dcp-hfm-raw-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    const auto path = directory / "input.json";
    auto input = Input("HfmReverb");
    input["HfmEvents"] = {{"IncludeVolume", true}, {"VolumeSampleStepM", 25}, {"OutputEventCsv", true}};
    {
        std::ofstream stream(path);
        stream << input;
    }
    AcousticExecutor executor(1);
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    const auto& part = Part(result, ResultKind::kEvents);
    std::vector<std::vector<ReverbRayEvent>> expected;
    std::string message;
    ASSERT_TRUE(FastAcoustic_HfmReverb(path.c_str(), expected, message)) << message;
    const auto groups = part.groupCount;
    ASSERT_EQ(groups, expected.size());
    ASSERT_GT(part.count, 0U);
    for (std::uint32_t group = 0; group < groups; ++group) {
        const auto begin = (group == 0 ? 0U : EndAt(part, group - 1));
        const auto end = EndAt(part, group);
        ASSERT_EQ(end - begin, expected[group].size());
        for (std::uint64_t i = begin; i < end; ++i) {
            const auto actual = codec::ReadRecord<codec::EventRecord>(part.values, i * codec::kEventBytes);
            const auto& event = expected[group][i - begin];
            EXPECT_EQ(actual.rayId, event.rayId);
            EXPECT_EQ(actual.eventIndex, event.eventIndex);
            EXPECT_EQ(actual.sourceIndex, event.sourceIndex);
            EXPECT_EQ(actual.frequencyIndex, event.frequencyIndex);
            EXPECT_EQ(actual.boundaryType, static_cast<std::uint8_t>(event.boundaryType));
            EXPECT_DOUBLE_EQ(actual.frequencyHz, event.frequencyHz);
            EXPECT_DOUBLE_EQ(actual.travelTimeS, event.travelTimeS);
            EXPECT_DOUBLE_EQ(actual.pathLengthM, event.pathLengthM);
            EXPECT_DOUBLE_EQ(actual.reflectionLossDb, event.reflectionLossDb);
            EXPECT_DOUBLE_EQ(actual.rayPNorm, event.rayPNorm);
            EXPECT_DOUBLE_EQ(actual.rayQNorm, event.rayQNorm);
            EXPECT_DOUBLE_EQ(actual.rayP1, event.rayP1);
            EXPECT_DOUBLE_EQ(actual.rayP2, event.rayP2);
            EXPECT_DOUBLE_EQ(actual.rayQ1, event.rayQ1);
            EXPECT_DOUBLE_EQ(actual.rayQ2, event.rayQ2);
        }
    }
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator()), 1);
    std::filesystem::remove_all(directory);
}

TEST(FastAcousticFullResult, ShortBoundaryMediumAndOrdinaryFrequencyIndexRemainUnavailable)
{
    AcousticExecutor executor(1);
    auto input = Input("CoherentReverb");
    input["ResultParts"] = {"events"};
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    const auto& part = Part(result, ResultKind::kEvents);
    ASSERT_GT(part.count, 0U);
    for (std::uint64_t i = 0; i < part.count; ++i) {
        const auto record = codec::ReadRecord<codec::EventRecord>(part.values, i * codec::kEventBytes);
        EXPECT_EQ(record.frequencyIndex, -1);
        EXPECT_EQ(record.boundaryMediumValid, 0);
        EXPECT_TRUE(std::isnan(record.boundaryCpMps));
        EXPECT_TRUE(std::isnan(record.boundaryCsMps));
        EXPECT_TRUE(std::isnan(record.boundaryRho));
    }
}

TEST(FastAcousticFullResult, BroadbandAndArrayDataMatchNativeAndUnretainedDataStayExplicit)
{
    AcousticExecutor executor(1);
    ThreadPool pool(1);
    auto input = Input("Coherent");
    input["freq"] = {1000.0, 1200.0};
    input["FrequencyWeights"] = {0.25, 0.75};
    input["ResultParts"] = {"broadband_intensity", "source_fields", "array_field", "array_weights", "coordinates"};
    auto bytes = Solve(input, executor);
    auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    EXPECT_EQ(Part(result, ResultKind::kSourceFields).status, ResultStatus::kNotRetained);
    EXPECT_EQ(Part(result, ResultKind::kArrayField).status, ResultStatus::kNotComputed);
    EXPECT_EQ(Part(result, ResultKind::kArrayWeights).status, ResultStatus::kNotComputed);
    input["TxVerticalArray"] = {{"Enable", true}, {"ElementDepths", {45.0, 55.0}}};
    bhc_interface original(pool);
    RunNative(input, original);
    const auto& output = original.getOutput_const();
    bytes = Solve(input, executor);
    result = codec::Decode(bytes, codec::ReadRequestContext(input));
    EXPECT_EQ(result.context.frequencyCount, 2U);
    const auto& intensity = Part(result, ResultKind::kBroadbandIntensity);
    ASSERT_EQ(intensity.count, output.broadbandIntensity.size());
    for (std::size_t i = 0; i < output.broadbandIntensity.size(); ++i) {
        EXPECT_FLOAT_EQ(codec::ReadScalar<float>(intensity.body, i * 4), output.broadbandIntensity[i]);
    }
    const auto& array = Part(result, ResultKind::kArrayField);
    EXPECT_FLOAT_EQ(codec::ReadScalar<float>(array.body, 0), output.u_VerticalArray[0].real());
    EXPECT_FLOAT_EQ(codec::ReadScalar<float>(array.body, 4), 0.0f);
    for (std::uint32_t frequency = 0; frequency < 2; ++frequency) {
        const auto& native = output.broadbandSourceFields.at(frequency);
        const auto cells = static_cast<std::size_t>(result.context.depthCount) * result.context.rangeCount;
        ASSERT_EQ(native.size(), cells * Part(result, ResultKind::kSourceFields).sourceCount);
        for (std::uint32_t source = 0; source < Part(result, ResultKind::kSourceFields).sourceCount; ++source) {
            const auto& field = Part(result, ResultKind::kSourceFields, frequency, source);
            ASSERT_EQ(field.count, cells);
            for (std::size_t i = 0; i < cells; ++i) {
                const auto& expected = native[source * cells + i];
                EXPECT_FLOAT_EQ(codec::ReadScalar<float>(field.body, i * 8), expected.real());
                EXPECT_FLOAT_EQ(codec::ReadScalar<float>(field.body, i * 8 + 4), expected.imag());
            }
        }
        const auto& weights = Part(result, ResultKind::kArrayWeights, frequency);
        const auto& nativeWeights = output.txArrayElementsByFrequency.at(frequency);
        ASSERT_EQ(weights.count, nativeWeights.size());
        for (std::size_t i = 0; i < nativeWeights.size(); ++i) {
            const auto record = codec::ReadRecord<codec::ArrayWeightRecord>(weights.body, i * codec::kArrayWeightBytes);
            EXPECT_DOUBLE_EQ(record.weightReal, nativeWeights[i].weight.real());
            EXPECT_DOUBLE_EQ(record.weightImag, nativeWeights[i].weight.imag());
        }
    }
}

TEST(FastAcousticFullResult, ExplicitCollisionCollectionMatchesIndependentNativeRecords)
{
    AcousticExecutor executor(1);
    ThreadPool pool(1);
    auto input = Input("Coherent");
    input["ResultParts"] = {"collisions"};
    bhc_interface original(pool);
    original.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    original.from_json_value(input);
    original.getParams().legacyRayCollisionOutput = true;
    original.setNumThreads(1);
    original.run();
    const auto& groups = original.getOutput_const().allRayCollsions;
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    const auto& part = Part(result, ResultKind::kCollisions);
    ASSERT_EQ(codec::ReadScalar<std::uint32_t>(part.body, 0), groups.size());
    for (std::size_t group = 0; group < groups.size(); ++group) {
        const auto begin = (group == 0 ? 0U : EndAt(part, group - 1));
        const auto end = EndAt(part, group);
        ASSERT_EQ(end - begin, groups[group].size());
        for (std::uint64_t i = begin; i < end; ++i) {
            const auto record = codec::ReadRecord<codec::CollisionRecord>(part.values, i * codec::kCollisionBytes);
            const auto& expected = groups[group][i - begin];
            EXPECT_EQ(record.numBotBnc, expected.NumBotBnc);
            EXPECT_DOUBLE_EQ(record.x1, expected.x1);
            EXPECT_DOUBLE_EQ(record.z1, expected.z1);
            EXPECT_DOUBLE_EQ(record.x2, expected.x2);
            EXPECT_DOUBLE_EQ(record.z2, expected.z2);
        }
    }
}

TEST(FastAcousticFullResult, EigenRaysAndArrivalsKeepIndependentNativeProducts)
{
    AcousticExecutor executor(1);
    ThreadPool pool(1);
    const auto input = Input("EigenArrivals");
    bhc_interface original(pool);
    RunNative(input, original);
    const auto& output = original.getOutput_const();
    ASSERT_NE(output.eigenInfo.eigenRayInfo, nullptr);
    const auto& nativeRays = *output.eigenInfo.eigenRayInfo;
    ASSERT_GT(nativeRays.NRays, 0);
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    EXPECT_EQ(result.parts.size(), 2U);
    const auto& rays = Part(result, ResultKind::kEigenRays);
    ASSERT_EQ(rays.groupCount, nativeRays.NRays);
    EXPECT_EQ(rays.descriptors.size(), rays.groupCount * sizeof(double));
    for (std::uint32_t i = 0; i < rays.groupCount; ++i) {
        const auto& expected = nativeRays.rayResult[i];
        EXPECT_DOUBLE_EQ(codec::ReadScalar<double>(rays.descriptors, i * 8), expected.SrcDeclAngle);
        const auto begin = i == 0 ? 0U : EndAt(rays, i - 1);
        const auto end = EndAt(rays, i);
        ASSERT_EQ(end - begin, expected.Nsteps);
        for (auto point = begin; point < end; ++point)
            ExpectRayPoint(
                codec::ReadRecord<codec::RayPointRecord>(rays.values, point * codec::kRayPointBytes),
                expected.Ray[point - begin]
            );
    }
    const auto& arrivals = Part(result, ResultKind::kArrivals);
    ASSERT_EQ(arrivals.groupCount, output.arrInfo.NArr.size());
    for (std::uint32_t group = 0; group < arrivals.groupCount; ++group) {
        const auto begin = group == 0 ? 0U : EndAt(arrivals, group - 1);
        EXPECT_EQ(EndAt(arrivals, group) - begin, output.arrInfo.NArr(group));
    }
}

TEST(FastAcousticFullResult, RayWaitsOnlyForItsOwnNativeGroup)
{
    ThreadPool pool(2);
    std::promise<void> entered;
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto unrelated = pool.enqueue([&] {
        entered.set_value();
        gate.wait();
    });
    entered.get_future().wait();
    auto future = std::async(std::launch::async, [&] {
        bhc_interface original(pool);
        RunNative(Input("Ray"), original);
        return original.getOutput_const().rayInfo.NRays;
    });
    const auto status = future.wait_for(std::chrono::seconds(5));
    release.set_value();
    unrelated.get();
    EXPECT_GT(future.get(), 0);
    EXPECT_EQ(status, std::future_status::ready);
}

TEST(FastAcousticFullResult, RejectsInvalidSelectionAndKeepsThePoolReusable)
{
    AcousticExecutor executor(1);
    const auto before = Solve(Input("Coherent"), executor);
    auto invalid = Input("Ray");
    invalid["RunType"] = "unknown";
    auto missingAngles = Input("Ray");
    missingAngles.erase("Angles");
    for (const auto& input : {invalid, nlohmann::json::object(), missingAngles}) {
        const auto result = executor.Execute(input, {});
        ASSERT_FALSE(result.outcome.IsSucceeded());
        EXPECT_EQ(result.outcome.Code(), ExecutionCode::kInvalidArgument);
        EXPECT_FALSE(result.outcome.message.empty());
    }
    for (const auto& selection :
         {nlohmann::json::array(), nlohmann::json("tl"), nlohmann::json::array({"tl", "tl"}),
          nlohmann::json::array({"unknown"}), nlohmann::json::array({"rays"})}) {
        auto input = Input("Coherent");
        input["ResultParts"] = selection;
        const auto result = executor.Execute(input, {});
        ASSERT_FALSE(result.outcome.IsSucceeded()) << selection;
        EXPECT_EQ(result.outcome.Code(), ExecutionCode::kInvalidArgument) << selection;
    }
    EXPECT_EQ(Solve(Input("Coherent"), executor), before);
    EXPECT_TRUE(executor.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
}

TEST(FastAcousticFullResult, NativeParserRejectsInvalidReceiverAxesBeforeAllocation)
{
    ThreadPool pool(1);
    const std::vector<nlohmann::json> invalidCounts{
        0,
        -1,
        1.5,
        2.0,
        "1",
        nullptr,
        true,
        static_cast<std::int64_t>(std::numeric_limits<int>::max()) + 1,
        std::uint64_t{4294967297},
        std::numeric_limits<std::uint64_t>::max()
    };
    for (const auto& [axis, field] : {std::pair{"RecvRange", "NRr"}, std::pair{"RecvDepth", "NRz"}}) {
        auto input = Input("Coherent");
        input["Angles"]["NumRays"] = 0;
        input[axis] = nlohmann::json::array();
        bhc_interface original(pool);
        SCOPED_TRACE(axis);
        EXPECT_THROW(original.from_json_value(input), std::invalid_argument);
        for (const auto& count : invalidCounts) {
            SCOPED_TRACE(count.dump());
            input[axis] = {{"Start", 1.0}, {"End", 2.0}, {field, count}};
            EXPECT_THROW(original.from_json_value(input), std::invalid_argument);
        }
    }
}

TEST(FastAcousticFullResult, ExactByteBudgetAndPreExecutionStopDoNotPublishPayload)
{
    AcousticExecutor executor(1);
    const auto input = Input("Coherent");
    const auto expected = Solve(input, executor);
    AcousticExecutionOptions options;
    options.maxResultBytes = expected.size();
    EXPECT_TRUE(executor.Execute(input, options).outcome.IsSucceeded());
    --options.maxResultBytes;
    const auto oversized = executor.Execute(input, options);
    ASSERT_FALSE(oversized.outcome.IsSucceeded());
    EXPECT_EQ(oversized.outcome.Code(), ExecutionCode::kUnavailable);
    options.maxResultBytes = codec::kMaxResultBytes;
    options.stopRequested = [] { return true; };
    const auto stopped = executor.Execute(input, options);
    ASSERT_FALSE(stopped.outcome.IsSucceeded());
    EXPECT_EQ(stopped.outcome.Code(), ExecutionCode::kCancelled);
    options.deadline = std::chrono::steady_clock::now();
    const auto expired = executor.Execute(input, options);
    ASSERT_FALSE(expired.outcome.IsSucceeded());
    EXPECT_EQ(expired.outcome.Code(), ExecutionCode::kTimeout);
}
TEST(FastAcousticFullResult, CancellationDuringEncodingDiscardsThePartialPacketAndPoolRecovers)
{
    AcousticExecutor executor(1);
    auto input = Input("Coherent");
    input["RecvRange"] = {{"Start", 100.0}, {"End", 900.0}, {"NRr", 5000}};
    input["ResultParts"] = {"source_fields"};
    const auto expected = Solve(input, executor);
    AcousticExecutionOptions options;
    std::size_t checks = 0;
    // 入口、求解前后、结果前和首片段为前五次检查；第二片段前取消，丢弃首片段。
    constexpr std::size_t kSecondEncodingChunkCheck = 6;
    options.stopRequested = [&] { return ++checks == kSecondEncodingChunkCheck; };
    const auto cancelled = executor.Execute(input, options);
    ASSERT_FALSE(cancelled.outcome.IsSucceeded());
    EXPECT_EQ(cancelled.outcome.Code(), ExecutionCode::kCancelled);
    EXPECT_EQ(checks, kSecondEncodingChunkCheck);
    EXPECT_GT(cancelled.solveMs, 0);
    EXPECT_GT(cancelled.encodeMs, 0);
    EXPECT_EQ(Solve(input, executor), expected);
    EXPECT_TRUE(executor.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
}

TEST(FastAcousticFullResult, DeadlineDuringEncodingDiscardsThePartialPacketAndPoolRecovers)
{
    AcousticExecutor executor(1);
    auto input = Input("Coherent");
    input["RecvRange"] = {{"Start", 100.0}, {"End", 900.0}, {"NRr", 5000}};
    input["ResultParts"] = {"source_fields"};
    const auto expected = Solve(input, executor);
    AcousticExecutionOptions options;
    std::size_t checks = 0;
    // 在第一个编码片段的检查中让期限耗尽；该次停止回调返回 false，允许写入第一片段。
    // 第二片段开始前先检查期限并返回 Timeout，不再调用停止回调，也不交付部分正文。
    constexpr std::size_t kFirstEncodingChunkCheck = 5;
    options.stopRequested = [&] {
        if (++checks == kFirstEncodingChunkCheck) {
            options.deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
        }
        return false;
    };
    const auto expired = executor.Execute(input, options);
    ASSERT_FALSE(expired.outcome.IsSucceeded());
    EXPECT_EQ(expired.outcome.Code(), ExecutionCode::kTimeout);
    EXPECT_EQ(checks, kFirstEncodingChunkCheck);
    EXPECT_GT(expired.solveMs, 0);
    EXPECT_GT(expired.encodeMs, 0);
    EXPECT_EQ(Solve(input, executor), expected);
    EXPECT_TRUE(executor.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
}
}  // namespace

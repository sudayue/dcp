#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "AcousticResultCbor.h"
#include "FastAcoustic.h"
#include "FastAcousticInternal.h"
#include "FastAcousticOutput.h"
#include "ThreadPool.h"
#include "bhc_interface.h"

namespace {
namespace codec = fast_acoustic_result;
using codec::ResultKind;
using codec::ResultStatus;
using RecordFields = std::map<std::string, double>;

RecordFields Record(const std::vector<codec::RecordBlockView>& blocks, std::size_t index)
{
    for (const auto& block : blocks) {
        if (index < block.count) {
            RecordFields result;
            for (const auto& column : block.columns)
                result.emplace(std::string(column.name), column.values.Number(index));
            return result;
        }
        index -= block.count;
    }
    throw std::out_of_range("测试记录索引越界");
}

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

std::string Solve(const nlohmann::json& input, ThreadPool& pool)
{
    FastAcousticRunStatistics statistics;
    return FastAcousticCbor(input, pool, {}, statistics);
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
        const auto cells = static_cast<std::size_t>(part.shape[2]) * part.shape[3];
        const auto f = frequency == kNoSelection ? 0 : frequency;
        part.values.bytes = part.values.bytes.substr((f * part.sourceCount + source) * cells * 8, cells * 8);
        part.count = cells;
    }
    if (kind == ResultKind::kArrayWeights) {
        const auto selected = frequency == kNoSelection ? 0 : frequency;
        const auto begin = selected == 0 ? 0U : part.EndAt(selected - 1);
        const auto end = part.EndAt(selected);
        std::vector<codec::RecordBlockView> blocks;
        std::size_t offset = 0;
        for (auto block : part.blocks) {
            const auto originalCount = block.count;
            const auto start = std::max<std::size_t>(offset, begin);
            const auto finish = std::min<std::size_t>(offset + block.count, end);
            if (start < finish) {
                for (auto& c : block.columns)
                    c.values.bytes =
                        c.values.bytes.substr((start - offset) * c.values.Width(), (finish - start) * c.values.Width());
                block.count = finish - start;
                blocks.push_back(std::move(block));
            }
            offset += originalCount;
        }
        part.blocks = std::move(blocks);
        part.count = end - begin;
    }
    return part;
}
std::uint32_t EndAt(const codec::ResultPartView& part, std::size_t group)
{
    return part.EndAt(group);
}
void RunNative(const nlohmann::json& input, bhc_interface& original)
{
    original.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    original.from_json_value(input);
    original.setNumThreads(1);
    original.run();
}

void ExpectRayPoint(const RecordFields& actual, const Ray2DPoint& expected)
{
    EXPECT_EQ(actual.at("numTopBnc"), expected.NumTopBnc);
    EXPECT_EQ(actual.at("numBotBnc"), expected.NumBotBnc);
    EXPECT_DOUBLE_EQ(actual.at("xR"), expected.x.x());
    EXPECT_DOUBLE_EQ(actual.at("xZ"), expected.x.y());
    EXPECT_DOUBLE_EQ(actual.at("tR"), expected.t.x());
    EXPECT_DOUBLE_EQ(actual.at("tZ"), expected.t.y());
    EXPECT_DOUBLE_EQ(actual.at("pR"), expected.p.x());
    EXPECT_DOUBLE_EQ(actual.at("pZ"), expected.p.y());
    EXPECT_DOUBLE_EQ(actual.at("qR"), expected.q.x());
    EXPECT_DOUBLE_EQ(actual.at("qZ"), expected.q.y());
    EXPECT_DOUBLE_EQ(actual.at("c"), expected.c);
    EXPECT_DOUBLE_EQ(actual.at("amp"), expected.Amp);
    EXPECT_DOUBLE_EQ(actual.at("phase"), expected.Phase);
    EXPECT_DOUBLE_EQ(actual.at("tauReal"), expected.tau.real());
    EXPECT_DOUBLE_EQ(actual.at("tauImag"), expected.tau.imag());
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
        FastAcousticResultSelection context;
        context.mode = codec::ReadMode(input.value("RunType", std::string("Coherent")));
        const auto frequencyCount = input["freq"].is_array() ? input["freq"].size() : 1;
        context.parts.clear();
        input["ResultParts"] = nlohmann::json::array();
        for (unsigned id = 1; id <= 11; ++id) {
            const auto kind = static_cast<ResultKind>(id);
            if (codec::SupportsResult(context.mode, frequencyCount, kind)) {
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
        std::vector<double> tl;
        if (std::ranges::find(context.parts, ResultKind::kTl) != context.parts.end())
            tl = CalculateFastAcousticTl(native);
        FastAcousticOutputOptions options;
        const auto bytes = EncodeFastAcousticCbor(native, context, tl, options);
        options.maxResultBytes = bytes.size();
        EXPECT_EQ(EncodeFastAcousticCbor(native, context, tl, options), bytes);
        --options.maxResultBytes;
        EXPECT_THROW(EncodeFastAcousticCbor(native, context, tl, options), std::length_error);
        const auto decoded = codec::Decode(bytes);
        ASSERT_EQ(decoded.parts.size(), context.parts.size());
        for (std::size_t i = 0; i < context.parts.size(); ++i)
            EXPECT_EQ(decoded.parts[i].kind, context.parts[i]);
    }
    EXPECT_EQ(seen.size(), 11U);
}

TEST(FastAcousticFullResult, EveryModeReturnsOnlyItsPrimaryResultsByDefault)
{
    ThreadPool outputPool(1);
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
        const auto bytes = Solve(input, outputPool);
        const auto result = codec::Decode(bytes);
        std::set<ResultKind> actual;
        for (const auto& part : result.parts) {
            actual.insert(part.kind);
            EXPECT_EQ(part.status, ResultStatus::kAvailable);
        }
        EXPECT_EQ(actual, expected);
    }
    EXPECT_TRUE(outputPool.CloseAndDrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
}

TEST(FastAcousticFullResult, RayIrregularCoordinatesKeepTheActualReceiverAxes)
{
    ThreadPool outputPool(1);
    auto input = Input("Ray");
    input["GridType"] = "Irregular";
    input["RecvDepth"] = {20.0, 50.0, 80.0};
    input["RecvRange"] = {100.0, 300.0, 500.0};
    input["ResultParts"] = {"rays", "coordinates"};
    ThreadPool pool(1);
    bhc_interface original(pool);
    RunNative(input, original);
    const auto bytes = Solve(input, outputPool);
    const auto result = codec::Decode(bytes);
    const auto& coordinates = Part(result, ResultKind::kCoordinates);
    const auto checkAxis = [&](std::string_view name, const auto& expected) {
        const auto& axis = coordinates.Coordinate(name);
        ASSERT_EQ(axis.Size(), expected.size());
        for (std::size_t i = 0; i < axis.Size(); ++i)
            EXPECT_DOUBLE_EQ(axis.Read<double>(i), expected[i]);
    };
    const auto& params = original.getParams_const();
    checkAxis("sourceDepths", params.Pos->Sz);
    checkAxis("receiverDepths", params.Pos->Rz);
    checkAxis("receiverRanges", params.Pos->Rr);
    checkAxis("launchAngles", params.Angles->alpha);
    checkAxis("frequencies", params.freqinfo->freqvec);
    checkAxis("weights", params.freqinfo->weights);
    EXPECT_EQ(Part(result, ResultKind::kRays).status, ResultStatus::kAvailable);
}

TEST(FastAcousticFullResult, CervenyPressureAgreesAcrossSparseAndNonuniformReceiverRanges)
{
    ThreadPool pool(1);
    auto input = Input("Coherent");
    input["BeamType"] = "C";
    input["BeamWidth"] = "Minimum";
    input["ResultParts"] = {"source_fields"};

    const std::vector<double> ranges{1.0, 11.0, 21.0, 31.0, 41.0, 51.0, 61.0};
    input["RecvRange"] = ranges;
    const auto referenceBytes = Solve(input, pool);
    const auto reference = Part(codec::Decode(referenceBytes), ResultKind::kSourceFields);

    // 1 m 在首步内；51 m 作为末点时，积分步可能越过它。同一坐标声压与其他接收距离无关。
    const std::vector<std::vector<std::size_t>> selections{{0}, {5}, {0, 5}, {0, 2, 5}};
    for (const auto& indices : selections) {
        input["RecvRange"] = nlohmann::json::array();
        for (const auto index : indices) {
            input["RecvRange"].push_back(ranges[index]);
        }
        const auto bytes = Solve(input, pool);
        const auto field = Part(codec::Decode(bytes), ResultKind::kSourceFields);
        ASSERT_EQ(field.count, indices.size());
        for (std::size_t i = 0; i < indices.size(); ++i) {
            SCOPED_TRACE(ranges[indices[i]]);
            const float real = reference.values.Read<float>(2 * indices[i]);
            const float imaginary = reference.values.Read<float>(2 * indices[i] + 1);
            ASSERT_GT(std::hypot(real, imaginary), 0.0f);
            EXPECT_FLOAT_EQ(field.values.Read<float>(2 * i), real);
            EXPECT_FLOAT_EQ(field.values.Read<float>(2 * i + 1), imaginary);
        }
    }
}

TEST(FastAcousticFullResult, SourceAndArrayFieldsAndTlMatchIndependentNativeNumerics)
{
    ThreadPool outputPool(1);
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
        const auto bytes = Solve(input, outputPool);
        const auto result = codec::Decode(bytes);
        EXPECT_EQ(Part(result, ResultKind::kSourceFields).sourceCount, 2U);
        const auto& tl = Part(result, ResultKind::kTl);
        EXPECT_EQ(tl.count, expectedTl.size());
        for (std::size_t i = 0; i < expectedTl.size(); ++i) {
            const auto actual = tl.values.Read<double>((i * 8) / sizeof(double));
            EXPECT_EQ(std::bit_cast<std::uint64_t>(actual), std::bit_cast<std::uint64_t>(expectedTl[i]));
        }
        for (std::uint32_t source = 0; source < 2; ++source) {
            const auto& field = Part(result, ResultKind::kSourceFields, 0, source);
            EXPECT_FLOAT_EQ(field.values.Read<float>((0) / sizeof(float)), output.u_AllSources[source].real());
            EXPECT_FLOAT_EQ(field.values.Read<float>((4) / sizeof(float)), output.u_AllSources[source].imag());
        }
        const auto& field = Part(result, ResultKind::kArrayField);
        EXPECT_FLOAT_EQ(field.values.Read<float>((0) / sizeof(float)), output.u_VerticalArray[0].real());
        EXPECT_FLOAT_EQ(field.values.Read<float>((4) / sizeof(float)), output.u_VerticalArray[0].imag());
        const auto& weights = Part(result, ResultKind::kArrayWeights);
        ASSERT_EQ(weights.count, output.txArrayElements.size());
        for (std::size_t i = 0; i < output.txArrayElements.size(); ++i) {
            const auto actual = Record(weights.blocks, i);
            const auto& expected = output.txArrayElements[i];
            EXPECT_DOUBLE_EQ(actual.at("depth"), expected.depth);
            EXPECT_DOUBLE_EQ(actual.at("amplitude"), expected.amplitude);
            EXPECT_DOUBLE_EQ(actual.at("phaseRad"), expected.phaseRad);
            EXPECT_DOUBLE_EQ(actual.at("soundSpeed"), expected.soundSpeed);
            EXPECT_DOUBLE_EQ(actual.at("weightReal"), expected.weight.real());
            EXPECT_DOUBLE_EQ(actual.at("weightImag"), expected.weight.imag());
        }
        EXPECT_EQ(Part(result, ResultKind::kCoordinates).status, ResultStatus::kAvailable);
    }
}

TEST(FastAcousticFullResult, RayPointOrderAndComplexDelayMatchIndependentNativeStorage)
{
    ThreadPool outputPool(1);
    ThreadPool pool(1);
    const auto input = Input("Ray");
    bhc_interface original(pool);
    RunNative(input, original);
    const auto& info = original.getOutput_const().rayInfo;
    const auto bytes = Solve(input, outputPool);
    const auto result = codec::Decode(bytes);
    const auto& part = Part(result, ResultKind::kRays);
    const auto rays = part.groupCount;
    ASSERT_EQ(rays, static_cast<std::uint32_t>(info.NRays));
    for (std::uint32_t ray = 0; ray < rays; ++ray) {
        const auto descriptor = Record(part.descriptorBlocks, ray);
        EXPECT_EQ(descriptor.at("sourceIndex"), 0);
        EXPECT_EQ(descriptor.at("angleIndex"), static_cast<std::int32_t>(ray));
        EXPECT_DOUBLE_EQ(descriptor.at("launchAngleDeg"), info.rayResult[ray].SrcDeclAngle);
        const auto begin = (ray == 0 ? 0U : EndAt(part, ray - 1));
        const auto end = EndAt(part, ray);
        ASSERT_EQ(end - begin, static_cast<std::uint64_t>(info.rayResult[ray].Nsteps));
        for (std::uint64_t point = begin; point < end; ++point) {
            const auto actual = Record(part.pointBlocks, point);
            const auto& expected = info.rayResult[ray].Ray[point - begin];
            ExpectRayPoint(actual, expected);
        }
    }
}

TEST(FastAcousticFullResult, ArrivalsRetainGroupingAndUndefinedAzimuth)
{
    ThreadPool outputPool(1);
    ThreadPool pool(1);
    const auto input = Input("Arrivals");
    bhc_interface original(pool);
    RunNative(input, original);
    const auto& info = original.getOutput_const().arrInfo;
    const auto bytes = Solve(input, outputPool);
    const auto result = codec::Decode(bytes);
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
            const auto actual = Record(part.blocks, i);
            const auto& expected = info.Arr[group * info.MaxNArr + i - begin];
            EXPECT_EQ(actual.at("numTopBnc"), expected.NTopBnc);
            EXPECT_EQ(actual.at("numBotBnc"), expected.NBotBnc);
            EXPECT_FLOAT_EQ(actual.at("srcDeclAngle"), expected.SrcDeclAngle);
            EXPECT_FLOAT_EQ(actual.at("rcvrDeclAngle"), expected.RcvrDeclAngle);
            EXPECT_FLOAT_EQ(actual.at("amplitude"), expected.A);
            EXPECT_FLOAT_EQ(actual.at("phase"), expected.Phase);
            EXPECT_TRUE(std::isnan(actual.at("srcAzimAngle")));
            EXPECT_TRUE(std::isnan(actual.at("rcvrAzimAngle")));
            EXPECT_DOUBLE_EQ(actual.at("delayReal"), expected.delay.real());
            EXPECT_DOUBLE_EQ(actual.at("delayImag"), expected.delay.imag());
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
    ThreadPool outputPool(1);
    const auto bytes = Solve(input, outputPool);
    const auto result = codec::Decode(bytes);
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
            const auto actual = Record(part.blocks, i);
            const auto& event = expected[group][i - begin];
            EXPECT_EQ(actual.at("rayId"), event.rayId);
            EXPECT_EQ(actual.at("eventIndex"), event.eventIndex);
            EXPECT_EQ(actual.at("sourceIndex"), event.sourceIndex);
            EXPECT_EQ(actual.at("frequencyIndex"), event.frequencyIndex);
            EXPECT_EQ(actual.at("boundaryType"), static_cast<std::uint8_t>(event.boundaryType));
            EXPECT_DOUBLE_EQ(actual.at("frequencyHz"), event.frequencyHz);
            EXPECT_DOUBLE_EQ(actual.at("travelTimeS"), event.travelTimeS);
            EXPECT_DOUBLE_EQ(actual.at("pathLengthM"), event.pathLengthM);
            EXPECT_DOUBLE_EQ(actual.at("reflectionLossDb"), event.reflectionLossDb);
            EXPECT_DOUBLE_EQ(actual.at("rayPNorm"), event.rayPNorm);
            EXPECT_DOUBLE_EQ(actual.at("rayQNorm"), event.rayQNorm);
            EXPECT_DOUBLE_EQ(actual.at("rayP1"), event.rayP1);
            EXPECT_DOUBLE_EQ(actual.at("rayP2"), event.rayP2);
            EXPECT_DOUBLE_EQ(actual.at("rayQ1"), event.rayQ1);
            EXPECT_DOUBLE_EQ(actual.at("rayQ2"), event.rayQ2);
        }
    }
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator()), 1);
    std::filesystem::remove_all(directory);
}

TEST(FastAcousticFullResult, ShortBoundaryMediumAndOrdinaryFrequencyIndexRemainUnavailable)
{
    ThreadPool outputPool(1);
    auto input = Input("CoherentReverb");
    input["ResultParts"] = {"events"};
    const auto bytes = Solve(input, outputPool);
    const auto result = codec::Decode(bytes);
    const auto& part = Part(result, ResultKind::kEvents);
    ASSERT_GT(part.count, 0U);
    for (std::uint64_t i = 0; i < part.count; ++i) {
        const auto record = Record(part.blocks, i);
        EXPECT_EQ(record.at("frequencyIndex"), -1);
        EXPECT_EQ(record.at("boundaryMediumValid"), 0);
        EXPECT_TRUE(std::isnan(record.at("boundaryCpMps")));
        EXPECT_TRUE(std::isnan(record.at("boundaryCsMps")));
        EXPECT_TRUE(std::isnan(record.at("boundaryRho")));
    }
}

TEST(FastAcousticFullResult, BroadbandAndArrayDataMatchNativeAndUnretainedDataStayExplicit)
{
    ThreadPool outputPool(1);
    ThreadPool pool(1);
    auto input = Input("Coherent");
    input["freq"] = {1000.0, 1200.0};
    input["FrequencyWeights"] = {0.25, 0.75};
    input["ResultParts"] = {"broadband_intensity", "source_fields", "array_field", "array_weights", "coordinates"};
    auto bytes = Solve(input, outputPool);
    auto result = codec::Decode(bytes);
    EXPECT_EQ(Part(result, ResultKind::kSourceFields).status, ResultStatus::kNotRetained);
    EXPECT_EQ(Part(result, ResultKind::kArrayField).status, ResultStatus::kNotComputed);
    EXPECT_EQ(Part(result, ResultKind::kArrayWeights).status, ResultStatus::kNotComputed);
    input["TxVerticalArray"] = {{"Enable", true}, {"ElementDepths", {45.0, 55.0}}};
    bhc_interface original(pool);
    RunNative(input, original);
    const auto& output = original.getOutput_const();
    bytes = Solve(input, outputPool);
    result = codec::Decode(bytes);
    EXPECT_EQ(Part(result, ResultKind::kSourceFields).frequencyCount, 2U);
    const auto& intensity = Part(result, ResultKind::kBroadbandIntensity);
    ASSERT_EQ(intensity.count, output.broadbandIntensity.size());
    for (std::size_t i = 0; i < output.broadbandIntensity.size(); ++i) {
        EXPECT_FLOAT_EQ(intensity.values.Read<float>((i * 4) / sizeof(float)), output.broadbandIntensity[i]);
    }
    const auto& array = Part(result, ResultKind::kArrayField);
    EXPECT_FLOAT_EQ(array.values.Read<float>((0) / sizeof(float)), output.u_VerticalArray[0].real());
    EXPECT_FLOAT_EQ(array.values.Read<float>((4) / sizeof(float)), 0.0f);
    for (std::uint32_t frequency = 0; frequency < 2; ++frequency) {
        const auto& native = output.broadbandSourceFields.at(frequency);
        const auto& sourceField = Part(result, ResultKind::kSourceFields);
        const auto cells = static_cast<std::size_t>(sourceField.shape[2]) * sourceField.shape[3];
        ASSERT_EQ(native.size(), cells * Part(result, ResultKind::kSourceFields).sourceCount);
        for (std::uint32_t source = 0; source < Part(result, ResultKind::kSourceFields).sourceCount; ++source) {
            const auto& field = Part(result, ResultKind::kSourceFields, frequency, source);
            ASSERT_EQ(field.count, cells);
            for (std::size_t i = 0; i < cells; ++i) {
                const auto& expected = native[source * cells + i];
                EXPECT_FLOAT_EQ(field.values.Read<float>((i * 8) / sizeof(float)), expected.real());
                EXPECT_FLOAT_EQ(field.values.Read<float>((i * 8 + 4) / sizeof(float)), expected.imag());
            }
        }
        const auto& weights = Part(result, ResultKind::kArrayWeights, frequency);
        const auto& nativeWeights = output.txArrayElementsByFrequency.at(frequency);
        ASSERT_EQ(weights.count, nativeWeights.size());
        for (std::size_t i = 0; i < nativeWeights.size(); ++i) {
            const auto record = Record(weights.blocks, i);
            EXPECT_DOUBLE_EQ(record.at("weightReal"), nativeWeights[i].weight.real());
            EXPECT_DOUBLE_EQ(record.at("weightImag"), nativeWeights[i].weight.imag());
        }
    }
}

TEST(FastAcousticFullResult, ExplicitCollisionCollectionMatchesIndependentNativeRecords)
{
    ThreadPool outputPool(1);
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
    const auto bytes = Solve(input, outputPool);
    const auto result = codec::Decode(bytes);
    const auto& part = Part(result, ResultKind::kCollisions);
    ASSERT_EQ(part.groupCount, groups.size());
    for (std::size_t group = 0; group < groups.size(); ++group) {
        const auto begin = (group == 0 ? 0U : EndAt(part, group - 1));
        const auto end = EndAt(part, group);
        ASSERT_EQ(end - begin, groups[group].size());
        for (std::uint64_t i = begin; i < end; ++i) {
            const auto record = Record(part.blocks, i);
            const auto& expected = groups[group][i - begin];
            EXPECT_EQ(record.at("numBotBnc"), expected.NumBotBnc);
            EXPECT_DOUBLE_EQ(record.at("x1"), expected.x1);
            EXPECT_DOUBLE_EQ(record.at("z1"), expected.z1);
            EXPECT_DOUBLE_EQ(record.at("x2"), expected.x2);
            EXPECT_DOUBLE_EQ(record.at("z2"), expected.z2);
        }
    }
}

TEST(FastAcousticFullResult, EigenRaysAndArrivalsKeepIndependentNativeProducts)
{
    ThreadPool outputPool(1);
    ThreadPool pool(1);
    const auto input = Input("EigenArrivals");
    bhc_interface original(pool);
    RunNative(input, original);
    const auto& output = original.getOutput_const();
    ASSERT_NE(output.eigenInfo.eigenRayInfo, nullptr);
    const auto& nativeRays = *output.eigenInfo.eigenRayInfo;
    ASSERT_GT(nativeRays.NRays, 0);
    const auto bytes = Solve(input, outputPool);
    const auto result = codec::Decode(bytes);
    EXPECT_EQ(result.parts.size(), 2U);
    const auto& rays = Part(result, ResultKind::kEigenRays);
    ASSERT_EQ(rays.groupCount, nativeRays.NRays);
    for (std::uint32_t i = 0; i < rays.groupCount; ++i) {
        const auto& expected = nativeRays.rayResult[i];
        EXPECT_DOUBLE_EQ(Record(rays.descriptorBlocks, i).at("launchAngleDeg"), expected.SrcDeclAngle);
        const auto begin = i == 0 ? 0U : EndAt(rays, i - 1);
        const auto end = EndAt(rays, i);
        ASSERT_EQ(end - begin, expected.Nsteps);
        for (auto point = begin; point < end; ++point)
            ExpectRayPoint(Record(rays.pointBlocks, point), expected.Ray[point - begin]);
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
    ThreadPool outputPool(1);
    const auto before = Solve(Input("Coherent"), outputPool);
    auto invalid = Input("Ray");
    invalid["RunType"] = "unknown";
    auto missingAngles = Input("Ray");
    missingAngles.erase("Angles");
    for (const auto& input : {invalid, nlohmann::json::object(), missingAngles}) {
        try {
            static_cast<void>(Solve(input, outputPool));
            FAIL() << "非法请求不应产生结果";
        } catch (const std::invalid_argument& error) {
            EXPECT_FALSE(std::string(error.what()).empty());
        } catch (const nlohmann::json::exception& error) {
            EXPECT_FALSE(std::string(error.what()).empty());
        }
    }
    for (const auto& selection :
         {nlohmann::json::array(), nlohmann::json("tl"), nlohmann::json::array({"tl", "tl"}),
          nlohmann::json::array({"unknown"}), nlohmann::json::array({"rays"})}) {
        auto input = Input("Coherent");
        input["ResultParts"] = selection;
        SCOPED_TRACE(selection.dump());
        EXPECT_THROW(Solve(input, outputPool), std::invalid_argument);
    }
    EXPECT_EQ(Solve(Input("Coherent"), outputPool), before);
    EXPECT_TRUE(outputPool.CloseAndDrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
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

}  // namespace

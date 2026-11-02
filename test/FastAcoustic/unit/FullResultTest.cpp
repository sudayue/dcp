#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "AcousticExecutor.h"
#include "AcousticJsonWriter.h"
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
using dcp::fast_acoustic_plugin::AcousticExecutionCode;
using dcp::fast_acoustic_plugin::AcousticExecutionFailure;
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
    if (const auto* failure = std::get_if<AcousticExecutionFailure>(&result.value)) {
        throw std::runtime_error(failure->message);
    }
    return std::get<std::string>(std::move(result.value));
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
nlohmann::json JsonSolve(const nlohmann::json& input, AcousticExecutor& executor)
{
    AcousticExecutionOptions options;
    options.outputEncoding = dcp::fast_acoustic_plugin::AcousticResultEncoding::kJson;
    auto value = executor.Execute(input, options);
    if (const auto* failure = std::get_if<AcousticExecutionFailure>(&value.value))
        throw std::runtime_error(failure->message);
    return nlohmann::json::parse(std::get<std::string>(value.value));
}

void RunNative(const nlohmann::json& input, bhc_interface& original)
{
    original.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
    original.from_json_value(input);
    original.setNumThreads(1);
    original.run();
}

template <typename TValue>
void ExpectJsonNumber(const nlohmann::json& json, TValue expected)
{
    if constexpr (std::is_floating_point_v<TValue>) {
        if (std::isnan(expected)) {
            EXPECT_EQ(json, "NaN");
            return;
        }
        if (std::isinf(expected)) {
            EXPECT_EQ(json, expected < 0 ? "-Infinity" : "Infinity");
            return;
        }
    }
    ASSERT_TRUE(json.is_number());
    EXPECT_EQ(json.get<TValue>(), expected);
}
template <typename TRecord>
void ExpectJsonRecord(const nlohmann::json& json, std::string_view bytes, std::size_t index)
{
    const auto record = codec::ReadRecord<TRecord>(bytes, index * codec::RecordBytes<TRecord>());
    codec::VisitRecordFields(record, [&](std::string_view name, const auto& value) {
        ASSERT_TRUE(json.contains(std::string(name))) << name;
        ExpectJsonNumber(json.at(std::string(name)), value);
    });
}
void CompareRawAndJson(const codec::ResultView& raw, const nlohmann::json& json)
{
    EXPECT_EQ(json.at("RunType"), codec::ModeName(raw.context.mode));
    ASSERT_EQ(json.size(), raw.parts.size() + 1);
    const auto cells = static_cast<std::size_t>(raw.context.depthCount) * raw.context.rangeCount;
    for (const auto& part : raw.parts) {
        const auto& value = json.at(std::string(codec::KindName(part.kind)));
        if (part.kind == ResultKind::kSourceFields || part.kind == ResultKind::kArrayField ||
            part.kind == ResultKind::kArrayWeights) {
            std::string_view expected = "available";
            if (part.status == ResultStatus::kNotComputed)
                expected = "not_computed";
            else if (part.status == ResultStatus::kNotRetained)
                expected = "not_retained";
            EXPECT_EQ(value.at("status"), expected);
            if (part.status != ResultStatus::kAvailable) {
                EXPECT_EQ(value.size(), 1U);
                continue;
            }
        }
        switch (part.kind) {
            case ResultKind::kTl:
                ASSERT_EQ(value.at("TLout").size(), part.count);
                for (std::size_t i = 0; i < part.count; ++i)
                    ExpectJsonNumber(value["TLout"][i], codec::ReadScalar<double>(part.values, i * 8));
                break;
            case ResultKind::kBroadbandIntensity:
                ASSERT_EQ(value.at("values").size(), part.count);
                for (std::size_t i = 0; i < part.count; ++i)
                    ExpectJsonNumber(value["values"][i], codec::ReadScalar<float>(part.values, i * 4));
                break;
            case ResultKind::kSourceFields:
                ASSERT_EQ(value.at("values").size(), part.frequencyCount);
                for (std::size_t f = 0; f < part.frequencyCount; ++f) {
                    ASSERT_EQ(value["values"][f].size(), part.sourceCount);
                    for (std::size_t source = 0; source < part.sourceCount; ++source) {
                        ASSERT_EQ(value["values"][f][source].size(), cells);
                        for (std::size_t cell = 0; cell < cells; ++cell)
                            for (std::size_t c = 0; c < 2; ++c)
                                ExpectJsonNumber(
                                    value["values"][f][source][cell][c],
                                    codec::ReadScalar<float>(
                                        part.values, ((f * part.sourceCount + source) * cells + cell) * 8 + c * 4
                                    )
                                );
                    }
                }
                break;
            case ResultKind::kArrayField:
                ASSERT_EQ(value.at("values").size(), cells);
                for (std::size_t cell = 0; cell < cells; ++cell)
                    for (std::size_t c = 0; c < 2; ++c)
                        ExpectJsonNumber(
                            value["values"][cell][c], codec::ReadScalar<float>(part.values, cell * 8 + c * 4)
                        );
                break;
            case ResultKind::kRays:
            case ResultKind::kEigenRays: {
                const auto& rays = part.kind == ResultKind::kRays ? value : value.at("rays");
                ASSERT_EQ(rays.size(), part.groupCount);
                std::uint32_t begin = 0;
                for (std::uint32_t group = 0; group < part.groupCount; ++group) {
                    if (part.kind == ResultKind::kRays)
                        ExpectJsonRecord<codec::RayDescriptorRecord>(rays[group], part.descriptors, group);
                    else
                        ExpectJsonNumber(
                            rays[group]["launchAngleDeg"], codec::ReadScalar<double>(part.descriptors, group * 8)
                        );
                    const auto end = EndAt(part, group);
                    ASSERT_EQ(rays[group]["points"].size(), end - begin);
                    for (auto i = begin; i < end; ++i)
                        ExpectJsonRecord<codec::RayPointRecord>(rays[group]["points"][i - begin], part.values, i);
                    begin = end;
                }
                break;
            }
            case ResultKind::kArrivals: {
                ASSERT_EQ(value.at("values").size(), part.sourceCount);
                std::uint32_t begin = 0, group = 0;
                for (std::uint32_t source = 0; source < part.sourceCount; ++source)
                    for (std::uint32_t depth = 0; depth < raw.context.depthCount; ++depth)
                        for (std::uint32_t range = 0; range < raw.context.rangeCount; ++range, ++group) {
                            const auto& records = value["values"][source][depth][range];
                            const auto end = EndAt(part, group);
                            ASSERT_EQ(records.size(), end - begin);
                            for (auto i = begin; i < end; ++i)
                                ExpectJsonRecord<codec::ArrivalRecord>(records[i - begin], part.values, i);
                            begin = end;
                        }
                break;
            }
            case ResultKind::kEvents:
            case ResultKind::kCollisions: {
                ASSERT_EQ(value.at("groups").size(), part.groupCount);
                std::uint32_t begin = 0;
                for (std::uint32_t group = 0; group < part.groupCount; ++group) {
                    const auto end = EndAt(part, group);
                    ASSERT_EQ(value["groups"][group].size(), end - begin);
                    for (auto i = begin; i < end; ++i) {
                        if (part.kind == ResultKind::kEvents)
                            ExpectJsonRecord<codec::EventRecord>(value["groups"][group][i - begin], part.values, i);
                        else
                            ExpectJsonRecord<codec::CollisionRecord>(value["groups"][group][i - begin], part.values, i);
                    }
                    begin = end;
                }
                break;
            }
            case ResultKind::kArrayWeights: {
                std::size_t offset = 5;
                ASSERT_EQ(value.at("values").size(), part.frequencyCount);
                for (std::uint32_t f = 0; f < part.frequencyCount; ++f) {
                    const auto count = codec::ReadScalar<std::uint32_t>(part.body, offset);
                    offset += 4;
                    ASSERT_EQ(value["values"][f].size(), count);
                    const auto records = part.body.substr(offset, count * codec::kArrayWeightBytes);
                    for (std::uint32_t i = 0; i < count; ++i)
                        ExpectJsonRecord<codec::ArrayWeightRecord>(value["values"][f][i], records, i);
                    offset += records.size();
                }
                break;
            }
            case ResultKind::kCoordinates: {
                const std::array names{"sourceDepths", "receiverDepths", "receiverRanges",
                                       "launchAngles", "frequencies",    "weights"};
                std::size_t offset = 0;
                for (std::size_t axis = 0; axis < names.size(); ++axis) {
                    ASSERT_EQ(value.at(names[axis]).size(), part.coordinateCounts[axis]);
                    for (std::uint32_t i = 0; i < part.coordinateCounts[axis]; ++i, offset += 8)
                        ExpectJsonNumber(value[names[axis]][i], codec::ReadScalar<double>(part.values, offset));
                }
                break;
            }
        }
    }
}
TEST(FastAcousticFullResult, SameNativeSnapshotMatchesAllElevenResultsAcrossBothWriters)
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
        options.outputEncoding = dcp::fast_acoustic_plugin::AcousticResultEncoding::kJson;
        const auto text =
            dcp::fast_acoustic_plugin::EncodeAcousticResult(native, context, tl ? &*tl : nullptr, options);
        CompareRawAndJson(codec::Decode(bytes, context), nlohmann::json::parse(text));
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
        const auto json = JsonSolve(input, executor);
        EXPECT_EQ(json.at("RunType"), mode);
        EXPECT_EQ(json.size(), expected.size() + 1);
        for (auto kind : expected)
            EXPECT_TRUE(json.contains(std::string(codec::KindName(kind))));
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
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    EXPECT_EQ(result.context.depthCount, 3U);
    EXPECT_EQ(result.context.rangeCount, 3U);
    const auto& coordinates = Part(result, ResultKind::kCoordinates);
    EXPECT_EQ(codec::ReadScalar<std::uint32_t>(coordinates.body, 4), 3U);
    EXPECT_EQ(codec::ReadScalar<std::uint32_t>(coordinates.body, 8), 3U);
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
    EXPECT_EQ(JsonSolve(input, executor)["events"]["volume_loss"], "not_computed");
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
    EXPECT_EQ(JsonSolve(input, executor)["array_field"]["has_phase"], false);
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

TEST(FastAcousticFullResult, EigenArrivalsKeepIndependentProductsWithoutInventingAssociation)
{
    AcousticExecutor executor(1);
    const auto input = Input("EigenArrivals");
    const auto bytes = Solve(input, executor);
    const auto result = codec::Decode(bytes, codec::ReadRequestContext(input));
    EXPECT_EQ(result.parts.size(), 2U);
    const auto& rays = Part(result, ResultKind::kEigenRays);
    EXPECT_EQ(rays.descriptors.size(), rays.groupCount * sizeof(double));
    for (std::uint32_t i = 0; i < rays.groupCount; ++i)
        EXPECT_TRUE(std::isfinite(codec::ReadScalar<double>(rays.descriptors, i * 8)));
    const auto json = JsonSolve(input, executor);
    EXPECT_EQ(json["eigen_rays"]["association"], "not_retained");
    EXPECT_EQ(json["arrivals"]["truncation"], "unknown");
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
        const auto* failure = std::get_if<AcousticExecutionFailure>(&result.value);
        ASSERT_TRUE(failure);
        EXPECT_EQ(failure->code, AcousticExecutionCode::kInvalidArgument);
        EXPECT_FALSE(failure->message.empty());
    }
    for (const auto& selection :
         {nlohmann::json::array(), nlohmann::json("tl"), nlohmann::json::array({"tl", "tl"}),
          nlohmann::json::array({"unknown"}), nlohmann::json::array({"rays"})}) {
        auto input = Input("Coherent");
        input["ResultParts"] = selection;
        const auto result = executor.Execute(input, {});
        const auto* failure = std::get_if<AcousticExecutionFailure>(&result.value);
        ASSERT_TRUE(failure) << selection;
        EXPECT_EQ(failure->code, AcousticExecutionCode::kInvalidArgument) << selection;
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
    EXPECT_TRUE(std::holds_alternative<std::string>(executor.Execute(input, options).value));
    --options.maxResultBytes;
    const auto oversized = executor.Execute(input, options);
    const auto* failure = std::get_if<AcousticExecutionFailure>(&oversized.value);
    ASSERT_TRUE(failure);
    EXPECT_EQ(failure->code, AcousticExecutionCode::kUnavailable);
    options.maxResultBytes = codec::kMaxResultBytes;
    options.stopRequested = [] { return true; };
    const auto stopped = executor.Execute(input, options);
    failure = std::get_if<AcousticExecutionFailure>(&stopped.value);
    ASSERT_TRUE(failure);
    EXPECT_EQ(failure->code, AcousticExecutionCode::kCancelled);
    options.deadline = std::chrono::steady_clock::now();
    const auto expired = executor.Execute(input, options);
    failure = std::get_if<AcousticExecutionFailure>(&expired.value);
    ASSERT_TRUE(failure);
    EXPECT_EQ(failure->code, AcousticExecutionCode::kTimeout);
}
TEST(FastAcousticFullResult, JsonEncodingHonorsActualBudgetAndMidStreamStopAndRecovers)
{
    AcousticExecutor executor(1);
    auto input = Input("Coherent");
    input["RecvRange"] = {{"Start", 100.0}, {"End", 900.0}, {"NRr", 5000}};
    input["ResultParts"] = {"source_fields"};
    AcousticExecutionOptions options;
    options.outputEncoding = dcp::fast_acoustic_plugin::AcousticResultEncoding::kJson;
    const auto reference = executor.Execute(input, options);
    ASSERT_TRUE(std::holds_alternative<std::string>(reference.value));
    const auto& expected = std::get<std::string>(reference.value);
    ASSERT_GT(expected.size(), 65536U);
    options.maxResultBytes = expected.size();
    EXPECT_TRUE(std::holds_alternative<std::string>(executor.Execute(input, options).value));
    --options.maxResultBytes;
    const auto oversized = executor.Execute(input, options);
    ASSERT_TRUE(std::holds_alternative<AcousticExecutionFailure>(oversized.value));
    EXPECT_EQ(std::get<AcousticExecutionFailure>(oversized.value).code, AcousticExecutionCode::kUnavailable);
    options.maxResultBytes = codec::kMaxResultBytes;
    std::size_t checks = 0;
    // 入口/求解前后/根JSON/结果前五次；第六次发生在已写出约64KiB之后。
    options.stopRequested = [&] { return ++checks == 6; };
    const auto stopped = executor.Execute(input, options);
    ASSERT_TRUE(std::holds_alternative<AcousticExecutionFailure>(stopped.value));
    EXPECT_EQ(std::get<AcousticExecutionFailure>(stopped.value).code, AcousticExecutionCode::kCancelled);
    EXPECT_GT(stopped.encodeMs, 0);
    checks = 0;
    options.stopRequested = [&] {
        if (++checks == 5)
            options.deadline = std::chrono::steady_clock::now() - std::chrono::milliseconds(1);
        return false;
    };
    const auto expired = executor.Execute(input, options);
    ASSERT_TRUE(std::holds_alternative<AcousticExecutionFailure>(expired.value));
    EXPECT_EQ(std::get<AcousticExecutionFailure>(expired.value).code, AcousticExecutionCode::kTimeout);
    EXPECT_GT(expired.encodeMs, 0);
    options.deadline = std::chrono::steady_clock::time_point::max();
    options.stopRequested = {};
    const auto recovered = executor.Execute(input, options);
    ASSERT_TRUE(std::holds_alternative<std::string>(recovered.value));
    EXPECT_EQ(std::get<std::string>(recovered.value), expected);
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
    const auto* failure = std::get_if<AcousticExecutionFailure>(&cancelled.value);
    ASSERT_TRUE(failure);
    EXPECT_EQ(failure->code, AcousticExecutionCode::kCancelled);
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
    const auto* failure = std::get_if<AcousticExecutionFailure>(&expired.value);
    ASSERT_TRUE(failure);
    EXPECT_EQ(failure->code, AcousticExecutionCode::kTimeout);
    EXPECT_EQ(checks, kFirstEncodingChunkCheck);
    EXPECT_GT(expired.solveMs, 0);
    EXPECT_GT(expired.encodeMs, 0);
    EXPECT_EQ(Solve(input, executor), expected);
    EXPECT_TRUE(executor.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5)));
}
TEST(FastAcousticFullResult, JsonStreamsSpecialTokensAndChargesActualUtf8Bytes)
{
    using dcp::fast_acoustic_plugin::AcousticJsonWriter;
    AcousticJsonWriter writer(1000, [] {});
    writer.Object();
    writer.Key("values");
    writer.Array();
    writer.Number(std::numeric_limits<double>::quiet_NaN());
    writer.Number(std::numeric_limits<double>::infinity());
    writer.Number(-std::numeric_limits<double>::infinity());
    writer.End();
    writer.End();
    EXPECT_EQ(writer.Finish(), "{\"values\":[\"NaN\",\"Infinity\",\"-Infinity\"]}");
    AcousticJsonWriter exact(2, [] {});
    exact.Object();
    exact.End();
    EXPECT_EQ(exact.Finish(), "{}");
    AcousticJsonWriter tooSmall(1, [] {});
    tooSmall.Object();
    EXPECT_THROW(tooSmall.End(), std::length_error);
    AcousticJsonWriter stopped(1000, [] { throw std::runtime_error("已取消"); });
    EXPECT_THROW(stopped.Object(), std::runtime_error);
}

}  // namespace

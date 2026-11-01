#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <future>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>

#include "AcousticResultCodec.h"
#include "FastAcoustic.h"
#include "ThreadPool.h"
#include "bhc_interface.h"

namespace {
using Type = FastAcousticBlockType;
namespace codec = dcp::fast_acoustic_result;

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

const FastAcousticResultBlock& Block(const FastAcousticResult& result, Type type, const char* role = nullptr)
{
    for (const auto& block : result.blocks) {
        if (block.type == type && (!role || block.metadata.value("role", std::string()) == role))
            return block;
    }
    throw std::runtime_error("测试缺少结果块");
}

template <typename T>
const std::vector<T>& Column(const FastAcousticResultBlock& block, std::string_view name)
{
    for (const auto& column : block.columns) {
        if (column.name == name)
            return std::get<std::vector<T>>(column.values);
    }
    throw std::runtime_error("测试缺少数据列：" + std::string(name));
}

FastAcousticResult Solve(const nlohmann::json& input, ThreadPool& pool)
{
    FastAcousticResult result;
    std::string message;
    EXPECT_EQ(FastAcousticRun(input, pool, result, message), FastAcousticStatus::kSucceeded) << message;
    EXPECT_TRUE(message.empty());
    return result;
}

void EqualResult(const FastAcousticResult& left, const FastAcousticResult& right)
{
    ASSERT_EQ(left.blocks.size(), right.blocks.size());
    EXPECT_EQ(left.numThreads, right.numThreads);
    for (std::size_t i = 0; i < left.blocks.size(); ++i) {
        const auto& a = left.blocks[i];
        const auto& b = right.blocks[i];
        EXPECT_EQ(a.type, b.type);
        EXPECT_EQ(a.metadata, b.metadata);
        ASSERT_EQ(a.columns.size(), b.columns.size());
        for (std::size_t j = 0; j < a.columns.size(); ++j) {
            const auto& x = a.columns[j];
            const auto& y = b.columns[j];
            EXPECT_EQ(x.name, y.name);
            EXPECT_EQ(x.dimensions, y.dimensions);
            ASSERT_EQ(x.values.index(), y.values.index());
            std::visit(
                [&](const auto& values) {
                    const auto& other = std::get<std::decay_t<decltype(values)>>(y.values);
                    ASSERT_EQ(values.size(), other.size());
                    if (!values.empty()) {
                        EXPECT_EQ(std::memcmp(values.data(), other.data(), values.size() * sizeof(values[0])), 0);
                    }
                },
                x.values
            );
        }
    }
}

TEST(FastAcousticFullResult, DoesNotPublishUninitializedShortBoundaryMedium)
{
    ThreadPool pool(2);
    auto input = Input("CoherentReverb");
    const auto result = Solve(input, pool);
    const auto& events = Block(result, Type::kEvents, "tl_events");
    const auto& valid = Column<std::uint8_t>(events, "boundaryMediumValid");
    ASSERT_FALSE(valid.empty());
    for (std::size_t i = 0; i < valid.size(); ++i) {
        EXPECT_EQ(valid[i], 0);
        EXPECT_TRUE(std::isnan(Column<double>(events, "boundaryCpMps")[i]));
        EXPECT_TRUE(std::isnan(Column<double>(events, "boundaryCsMps")[i]));
        EXPECT_TRUE(std::isnan(Column<double>(events, "boundaryRho")[i]));
    }
}

TEST(FastAcousticFullResult, AllModesOwnValidResultsAndRoundTripWithoutExportingFiles)
{
    ThreadPool pool(1);
    for (const auto* mode :
         {"Coherent", "Incoherent", "SemiCoherent", "CoherentReverb", "IncoherentReverb", "SemiCoherentReverb", "Ray",
          "LightRay", "ReverbRay", "HfmReverb", "Arrivals", "EigenRay", "EigenArrivals"}) {
        SCOPED_TRACE(mode);
        auto input = Input(mode);
        input["HfmEvents"] = {{"OutputEventCsv", true}};
        const auto result = Solve(input, pool);
        ASSERT_FALSE(result.blocks.empty());
        EXPECT_EQ(result.blocks.front().metadata.at("run_type"), mode);
        EXPECT_EQ(result.blocks.front().metadata.at("velocity"), "not_computed");
        const auto size = codec::EncodedSize(result);
        const auto bytes = codec::Encode(result, size);
        EXPECT_EQ(size, bytes.size());
        EqualResult(result, codec::Decode(bytes));
        EXPECT_THROW(codec::Encode(result, size - 1), std::length_error);
    }
}

TEST(FastAcousticFullResult, MixedStandardJsonRetainsNestedValuesAcrossCoreAndCodec)
{
    ThreadPool pool(1);
    auto input = Input("Coherent");
    const auto label = std::string(4096, 'x') + "中文声学边界";
    input["mixed_standard_fixture"] = {{"label", label}, {"values", {1, 2, 3}}, {"nested", {{"名称", "声场"}}}};
    auto result = Solve(input, pool);
    ASSERT_FALSE(result.blocks.empty());
    // metadata 由 C++17 原核构造；C++20 接入层读取、扩展、编码并最终释放同一对象。
    auto& metadata = result.blocks.front().metadata;
    EXPECT_EQ(metadata.at("run_type"), "Coherent");
    metadata["mixed_standard_fixture"] = input.at("mixed_standard_fixture");
    input = nullptr;
    const auto bytes = codec::Encode(result, codec::EncodedSize(result));
    const auto decoded = codec::Decode(bytes);
    EqualResult(result, decoded);
    EXPECT_EQ(decoded.blocks.front().metadata.at("mixed_standard_fixture").at("label"), label);
    EXPECT_EQ(decoded.blocks.front().metadata.at("mixed_standard_fixture").at("nested").at("名称"), "声场");
}

TEST(FastAcousticFullResult, RayPointOrderAndComplexDelayMatchOriginalStorage)
{
    ThreadPool pool(1);
    const auto input = Input("Ray");
    bhc_interface original(pool);
    original.from_json_value(input);
    original.run();
    const auto result = Solve(input, pool);
    const auto& block = Block(result, Type::kRays);
    const auto& offsets = Column<std::uint64_t>(block, "offsets");
    const auto& positions = Column<double>(block, "x");
    const auto& delays = Column<double>(block, "tau");
    const auto& info = original.getOutput_const().rayInfo;
    ASSERT_EQ(offsets.size(), static_cast<std::size_t>(info.NRays) + 1);
    for (int ray = 0; ray < info.NRays; ++ray) {
        EXPECT_EQ(offsets[ray + 1] - offsets[ray], info.rayResult[ray].Nsteps);
        for (int j = 0; j < info.rayResult[ray].Nsteps; ++j) {
            const auto index = offsets[ray] + j;
            const auto& point = info.rayResult[ray].Ray[j];
            EXPECT_DOUBLE_EQ(positions[2 * index], point.x.x());
            EXPECT_DOUBLE_EQ(positions[2 * index + 1], point.x.y());
            EXPECT_DOUBLE_EQ(delays[2 * index], point.tau.real());
            EXPECT_DOUBLE_EQ(delays[2 * index + 1], point.tau.imag());
        }
    }
}

TEST(FastAcousticFullResult, ArrivalsRetainGroupingAndUndefinedAzimuth)
{
    ThreadPool pool(1);
    const auto input = Input("Arrivals");
    bhc_interface original(pool);
    original.from_json_value(input);
    original.run();
    const auto result = Solve(input, pool);
    const auto& block = Block(result, Type::kArrivals);
    const auto& offsets = Column<std::uint64_t>(block, "offsets");
    const auto& delays = Column<double>(block, "delay");
    const auto& amplitudes = Column<float>(block, "A");
    const auto& azimuth = Column<float>(block, "SrcAzimAngle");
    const auto& info = original.getOutput_const().arrInfo;
    ASSERT_EQ(offsets.size(), static_cast<std::size_t>(info.NArr.size()) + 1);
    ASSERT_GT(offsets.back(), 0U);
    for (int cell = 0; cell < info.NArr.size(); ++cell) {
        EXPECT_EQ(offsets[cell + 1] - offsets[cell], info.NArr(cell));
        for (int j = 0; j < info.NArr(cell); ++j) {
            const auto i = offsets[cell] + j;
            const auto& value = info.Arr[cell * info.MaxNArr + j];
            EXPECT_DOUBLE_EQ(delays[2 * i], value.delay.real());
            EXPECT_DOUBLE_EQ(delays[2 * i + 1], value.delay.imag());
            EXPECT_FLOAT_EQ(amplitudes[i], value.A);
            EXPECT_TRUE(std::isnan(azimuth[i]));
        }
    }
    // 同深度直达路径的时延应为300m/1500m/s；不把其它反射路径误当成直达。
    bool direct = false;
    for (std::size_t i = 0; i < amplitudes.size(); ++i)
        if (std::abs(delays[2 * i] - 0.2) < 1e-4)
            direct = true;
    EXPECT_TRUE(direct);
}

TEST(FastAcousticFullResult, HfmFileAndFullEventsRetainNativeOrderAndSignedDynamics)
{
    const auto directory =
        std::filesystem::temp_directory_path() /
        ("dcp-hfm-full-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    const auto path = directory / "input.json";
    auto input = Input("HfmReverb");
    input["HfmEvents"] = {{"IncludeVolume", true}, {"VolumeSampleStepM", 25}, {"OutputEventCsv", true}};
    {
        std::ofstream stream(path);
        stream << input;
    }
    ThreadPool pool(1);
    const auto result = Solve(input, pool);
    std::vector<std::vector<ReverbRayEvent>> events;
    std::string message;
    ASSERT_TRUE(FastAcoustic_HfmReverb(path.c_str(), events, message)) << message;
    const auto& block = Block(result, Type::kEvents);
    const auto& offsets = Column<std::uint64_t>(block, "offsets");
    const auto& times = Column<double>(block, "travelTimeS");
    const auto& p1 = Column<double>(block, "rayP1");
    const auto& ids = Column<std::int32_t>(block, "eventIndex");
    ASSERT_EQ(offsets.size(), events.size() + 1);
    ASSERT_GT(offsets.back(), 0U);
    for (std::size_t ray = 0; ray < events.size(); ++ray) {
        EXPECT_EQ(offsets[ray + 1] - offsets[ray], events[ray].size());
        for (std::size_t event = 0; event < events[ray].size(); ++event) {
            const auto i = offsets[ray] + event;
            EXPECT_DOUBLE_EQ(times[i], events[ray][event].travelTimeS);
            EXPECT_DOUBLE_EQ(p1[i], events[ray][event].rayP1);
            EXPECT_EQ(ids[i], events[ray][event].eventIndex);
        }
    }
    EXPECT_EQ(std::distance(std::filesystem::directory_iterator(directory), std::filesystem::directory_iterator()), 1);
    std::filesystem::remove_all(directory);
}

TEST(FastAcousticFullResult, RayWaitsOnlyForItsOwnGroup)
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
    auto future = std::async(std::launch::async, [&] { return Solve(Input("Ray"), pool); });
    const auto status = future.wait_for(std::chrono::seconds(5));
    release.set_value();
    unrelated.get();
    const auto result = future.get();
    EXPECT_EQ(status, std::future_status::ready);
    EXPECT_FALSE(Block(result, Type::kRays).columns.empty());
}

TEST(FastAcousticFullResult, BroadbandAndArrayReportOnlyRetainedQuantities)
{
    ThreadPool pool(1);
    auto input = Input("Coherent");
    input["freq"] = {1000.0, 1200.0};
    input["FrequencyWeights"] = {0.25, 0.75};
    auto result = Solve(input, pool);
    EXPECT_EQ(Block(result, Type::kBroadband).metadata.at("non_array_frequency_fields"), "not_retained");
    EXPECT_EQ(
        std::count_if(result.blocks.begin(), result.blocks.end(), [](const auto& b) { return b.type == Type::kField; }),
        0
    );
    input["TxVerticalArray"] = {{"Enable", true}, {"ElementDepths", {45.0, 55.0}}};
    result = Solve(input, pool);
    EXPECT_EQ(
        Block(result, Type::kField, "array_equivalent_field").metadata.at("quantity"), "sqrt_mean_intensity_no_phase"
    );
    const auto& field = Block(result, Type::kField, "frequency_source_field");
    EXPECT_EQ(field.metadata.at("frequency_hz"), 1000.0);
}

TEST(FastAcousticFullResult, FailureDoesNotReplaceCompletedResult)
{
    ThreadPool pool(1);
    auto result = Solve(Input("Ray"), pool);
    const auto before = codec::Encode(result, 1024 * 1024);
    auto invalid = Input("Ray");
    invalid["RunType"] = "unknown";
    auto missingAngles = Input("Ray");
    missingAngles.erase("Angles");
    std::string message;
    for (const auto& input : {invalid, nlohmann::json::object(), missingAngles}) {
        SCOPED_TRACE(input.dump());
        EXPECT_EQ(FastAcousticRun(input, pool, result, message), FastAcousticStatus::kInvalidArgument);
        EXPECT_FALSE(message.empty());
        EXPECT_EQ(codec::Encode(result, 1024 * 1024), before);
    }
    pool.Close();
    EXPECT_EQ(FastAcousticRun(Input("Ray"), pool, result, message), FastAcousticStatus::kExecutionFailed);
}

TEST(FastAcousticFullResult, RejectsInvalidReceiverAxesBeforeAllocationAndKeepsCompletedResult)
{
    ThreadPool pool(1);
    auto result = Solve(Input("Ray"), pool);
    const auto before = codec::Encode(result, 1024 * 1024);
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
        std::string message;
        SCOPED_TRACE(axis);
        EXPECT_EQ(FastAcousticRun(input, pool, result, message), FastAcousticStatus::kInvalidArgument);
        EXPECT_FALSE(message.empty());
        EXPECT_EQ(codec::Encode(result, 1024 * 1024), before);
        for (const auto& count : invalidCounts) {
            SCOPED_TRACE(count.dump());
            input[axis] = {{"Start", 1.0}, {"End", 2.0}, {field, count}};
            EXPECT_EQ(FastAcousticRun(input, pool, result, message), FastAcousticStatus::kInvalidArgument);
            EXPECT_FALSE(message.empty());
            EXPECT_EQ(codec::Encode(result, 1024 * 1024), before);
        }
    }
    std::string message;
    EXPECT_EQ(FastAcousticRun(Input("Coherent"), pool, result, message), FastAcousticStatus::kSucceeded) << message;
}

TEST(FastAcousticFullResult, CodecWritesFixedLittleEndianHeaderAndBinary64Bits)
{
    FastAcousticResult result;
    result.numThreads = 1;
    const std::uint64_t nanBits = 0x7ff8000000000042ULL;
    double nan;
    std::memcpy(&nan, &nanBits, sizeof(nan));
    result.blocks.push_back({Type::kMetadata, {{"num_threads", 1}}, {{"d", {3}, std::vector<double>{1.0, -0.0, nan}}}});
    const auto bytes = codec::Encode(result, 106);
    ASSERT_EQ(bytes.size(), 106U);
    // 独立固定期望：一个元数据块，块体长度82；不借用生产端序转换或尺寸计算。
    const std::array<unsigned char, 24> header{'B', 'A', 'C', '1', 1,  0, 0, 0, 1, 0, 0, 0,
                                               1,   0,   0,   0,   82, 0, 0, 0, 0, 0, 0, 0};
    const std::array<unsigned char, 24> values{0, 0, 0, 0,    0,    0, 0xf0, 0x3f, 0, 0, 0,    0,
                                               0, 0, 0, 0x80, 0x42, 0, 0,    0,    0, 0, 0xf8, 0x7f};
    EXPECT_EQ(std::memcmp(bytes.data(), header.data(), header.size()), 0);
    EXPECT_EQ(std::memcmp(bytes.data() + bytes.size() - values.size(), values.data(), values.size()), 0);
    EqualResult(result, codec::Decode(bytes));
}

TEST(FastAcousticFullResult, CodecRejectsMalformedContainersAndPreservesAllScalarTypes)
{
    FastAcousticResult result;
    result.numThreads = 1;
    result.blocks.push_back({Type::kMetadata, {{"num_threads", 1}}, {}});
    FastAcousticResultBlock block{Type::kRays};
    const std::uint32_t nanBits = 0x7fc12345U;
    float nan;
    std::memcpy(&nan, &nanBits, sizeof(nan));
    block.columns = {
        {"i", {1}, std::vector<std::int32_t>{-7}},
        {"u", {1}, std::vector<std::uint64_t>{std::numeric_limits<std::uint64_t>::max()}},
        {"f", {3}, std::vector<float>{nan, -0.0f, std::numeric_limits<float>::infinity()}},
        {"d", {2}, std::vector<double>{-0.0, std::numeric_limits<double>::quiet_NaN()}},
        {"b", {1}, std::vector<std::uint8_t>{255}},
        {"empty", {0}, std::vector<double>{}}
    };
    result.blocks.push_back(block);
    const auto bytes = codec::Encode(result, 4096);
    EqualResult(result, codec::Decode(bytes));
    for (std::size_t length = 0; length < bytes.size(); ++length)
        EXPECT_THROW(codec::Decode(std::string_view(bytes).substr(0, length)), std::exception) << length;
    EXPECT_THROW(codec::Decode(bytes + "x"), std::exception);
    auto corrupt = bytes;
    corrupt[12] = 2;
    EXPECT_THROW(codec::Decode(corrupt), std::exception);
    result.blocks.back().columns[0].dimensions = {std::numeric_limits<std::uint64_t>::max(), 2};
    EXPECT_THROW(codec::Encode(result, 4096), std::exception);
}
}  // namespace

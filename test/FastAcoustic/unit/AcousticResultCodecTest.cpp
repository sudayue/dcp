#include <bit>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "AcousticRecordTestSupport.h"
#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"
#include "AcousticResultWriter.h"

namespace {
namespace codec = fast_acoustic_result;
using dcp::fast_acoustic_test::RecordFields;
std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        throw std::runtime_error("无法读取独立夹具");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
std::filesystem::path FixtureDirectory()
{
    return std::filesystem::path(DCP_DAR1_FIXTURE_DIRECTORY).parent_path() / "compact";
}
RecordFields Record(std::string_view kind, std::string_view bytes, std::size_t offset)
{
    static const auto layouts = nlohmann::json::parse(ReadFile(FixtureDirectory() / "records.json"));
    return dcp::fast_acoustic_test::ReadRecordFields(layouts.at(std::string(kind)), bytes, offset);
}

std::string DoubleBytes(std::uint64_t bits)
{
    std::string value;
    for (unsigned i = 0; i < 8; ++i)
        value.push_back(static_cast<char>((bits >> (8 * i)) & 255));
    return value;
}
TEST(AcousticResultCodec, CompactTlIsExactlyIndependent120BytesAndBorrowsPayload)
{
    const auto path = FixtureDirectory();
    const auto bytes = ReadFile(path / "tl-3x5.bin");
    const auto context = codec::ReadRequestContext(nlohmann::json::parse(ReadFile(path / "tl-3x5.request.json")));
    const auto result = codec::Decode(bytes, context);
    ASSERT_EQ(bytes.size(), 120U);
    ASSERT_EQ(result.parts.size(), 1U);
    const auto* part = result.Find(codec::ResultKind::kTl);
    ASSERT_TRUE(part);
    EXPECT_EQ(part->values.data(), bytes.data());
    EXPECT_EQ(part->count, 15U);
    for (std::size_t i = 0; i < 15; ++i)
        EXPECT_DOUBLE_EQ(codec::ReadScalar<double>(part->values, i * 8), 10 + i);
}
TEST(AcousticResultCodec, IndependentFixturesRejectEveryTruncationAndTrailingBytes)
{
    std::size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(FixtureDirectory())) {
        if (entry.path().extension() != ".bin")
            continue;
        const auto request = entry.path().parent_path() / (entry.path().stem().string() + ".request.json");
        const auto context = codec::ReadRequestContext(nlohmann::json::parse(ReadFile(request)));
        const auto bytes = ReadFile(entry.path());
        SCOPED_TRACE(entry.path().filename());
        EXPECT_NO_THROW(codec::Decode(bytes, context));
        for (std::size_t size = 0; size < bytes.size(); ++size)
            EXPECT_THROW(codec::Decode(std::string_view(bytes).substr(0, size), context), std::exception) << size;
        EXPECT_THROW(codec::Decode(bytes + "x", context), std::exception);
        ++count;
    }
    EXPECT_EQ(count, 7U);
}
TEST(AcousticResultCodec, IndependentRecordsKeepScientificFieldPositionsAndMissingValues)
{
    const auto read = [](const std::string& name) { return ReadFile(FixtureDirectory() / name); };
    const auto events = read("tl-events.bin");
    const auto eventView =
        codec::Decode(events, codec::ReadRequestContext(nlohmann::json::parse(read("tl-events.request.json"))));
    const auto* eventPart = eventView.Find(codec::ResultKind::kEvents);
    ASSERT_TRUE(eventPart);
    const auto event = Record("Event", eventPart->values, 0);
    EXPECT_EQ(event.at("frequencyIndex"), -1);
    EXPECT_EQ(event.at("boundaryMediumValid"), 0);
    EXPECT_TRUE(std::isnan(event.at("boundaryCpMps")));
    EXPECT_DOUBLE_EQ(event.at("rayP1"), -2.5);
    EXPECT_DOUBLE_EQ(event.at("rayQ2"), 3.5);
    const auto eigen = read("eigen-arrivals.bin");
    const auto eigenView =
        codec::Decode(eigen, codec::ReadRequestContext(nlohmann::json::parse(read("eigen-arrivals.request.json"))));
    const auto point = Record("RayPoint", eigenView.Find(codec::ResultKind::kEigenRays)->values, 0);
    EXPECT_DOUBLE_EQ(point.at("xR"), 123);
    EXPECT_DOUBLE_EQ(point.at("tauImag"), -.001);
    const auto arrival = Record("Arrival", eigenView.Find(codec::ResultKind::kArrivals)->values, 0);
    EXPECT_TRUE(std::isnan(arrival.at("srcAzimAngle")));
    EXPECT_TRUE(std::isnan(arrival.at("rcvrAzimAngle")));
    EXPECT_DOUBLE_EQ(arrival.at("delayReal"), .123);
}

TEST(AcousticResultCodec, RejectsBadEndsStatusAndActualRaySourcesBeforeRecordAllocation)
{
    const auto path = FixtureDirectory();
    auto request = nlohmann::json::parse(ReadFile(path / "rays-actual-source.request.json"));
    auto bytes = ReadFile(path / "rays-actual-source.bin");
    const auto context = codec::ReadRequestContext(request);
    const auto result = codec::Decode(bytes, context);
    EXPECT_EQ(result.parts.front().sourceCount, 3U);
    bytes[8] = 3;  // sourceIndex与局部actualSourceCount相等，属于越界。
    EXPECT_THROW(codec::Decode(bytes, context), std::invalid_argument);
    bytes = ReadFile(path / "collisions.bin");
    request = nlohmann::json::parse(ReadFile(path / "collisions.request.json"));
    bytes[8] = 0;  // 第二组累计终点小于第一组。
    EXPECT_THROW(codec::Decode(bytes, codec::ReadRequestContext(request)), std::invalid_argument);
    request = {{"ResultParts", {"array_field"}}};
    EXPECT_THROW(codec::Decode(std::string(1, '\3'), codec::ReadRequestContext(request)), std::invalid_argument);
    const auto empty = codec::Decode(std::string(1, '\1'), codec::ReadRequestContext(request));
    EXPECT_EQ(empty.parts.front().status, codec::ResultStatus::kNotComputed);
}
TEST(AcousticResultCodec, TlChecksEveryNonFiniteBitPatternAndPreservesValidBits)
{
    codec::RequestContext context;
    context.depthCount = context.rangeCount = 1;
    for (const auto bits : {0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x7ff0000000000001ULL, 0x7ff8000000000001ULL})
        EXPECT_THROW(codec::Decode(DoubleBytes(bits), context), std::invalid_argument);
    for (const auto bits : {0ULL, 0x8000000000000000ULL, 1ULL, 0x7fefffffffffffffULL}) {
        const auto bytes = DoubleBytes(bits);
        const auto result = codec::Decode(bytes, context);
        EXPECT_EQ(std::bit_cast<std::uint64_t>(codec::ReadScalar<double>(result.parts[0].values, 0)), bits);
    }
}
TEST(AcousticResultCodec, ProfileUsesDefaultsAndDoesNotGuessAutomaticAnglesOrActualSources)
{
    auto context = codec::ReadRequestContext({{"Angles", {{"NumRays", 0}}}});
    EXPECT_EQ(context.depthCount, 11U);
    EXPECT_EQ(context.rangeCount, 10U);
    EXPECT_EQ(context.frequencyCount, 1U);
    context = codec::ReadRequestContext({{"RunType", "HFMReverb"}});
    EXPECT_EQ(context.mode, codec::RunMode::kHfmReverb);
    EXPECT_EQ(context.parts, (std::vector{codec::ResultKind::kEvents}));
    EXPECT_THROW(codec::ReadRequestContext({{"RecvDepth", nlohmann::json::object()}}), std::invalid_argument);
    EXPECT_THROW(codec::ReadRequestContext({{"ResultParts", {"tl", "tl"}}}), std::invalid_argument);
    EXPECT_THROW(codec::ReadRequestContext({{"ResultFormat", "json"}}), std::invalid_argument);
}
TEST(AcousticResultCodec, UnavailableAndRayResultsDoNotApplyUnconsumedGridByteLimits)
{
    codec::RequestContext context;
    context.depthCount = context.rangeCount = std::numeric_limits<int>::max();
    context.frequencyCount = 2;
    context.parts = {codec::ResultKind::kSourceFields};
    EXPECT_NO_THROW(codec::Decode(std::string(1, static_cast<char>(2)), context));
    context.mode = codec::RunMode::kRay;
    context.frequencyCount = 1;
    context.parts = {codec::ResultKind::kRays};
    const std::string emptyRay("\1\0\0\0\0\0\0\0", 8);
    EXPECT_NO_THROW(codec::Decode(emptyRay, context));
}
TEST(AcousticResultCodec, WriterHonorsExactBudgetAndDoesNotKeepDirectoryState)
{
    codec::ResultWriter writer(8, 8);
    writer.Write<double>(80);
    EXPECT_EQ(writer.Finish(), DoubleBytes(std::bit_cast<std::uint64_t>(80.0)));
    EXPECT_THROW(writer.Finish(), std::logic_error);
    EXPECT_THROW(codec::ResultWriter(8, 7), std::length_error);
    codec::ResultWriter shortWriter(8);
    EXPECT_THROW(shortWriter.Finish(), std::logic_error);
    EXPECT_THROW(shortWriter.WriteValues<double>(std::array<double, 2>{1, 2}), std::length_error);
}
}  // namespace

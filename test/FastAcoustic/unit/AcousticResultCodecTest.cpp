#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include <gtest/gtest.h>
#include <tinycbor/cbor.h>

#include "AcousticResultCbor.h"

namespace {
namespace codec = fast_acoustic_result;
std::string ReadFile(const std::filesystem::path& path)
{
    std::ifstream stream(path, std::ios::binary);
    if (!stream)
        throw std::runtime_error("无法读取独立CBOR夹具");
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}
std::filesystem::path FixtureDirectory()
{
    return std::filesystem::path(DCP_DAR1_FIXTURE_DIRECTORY).parent_path() / "cbor";
}
std::string TlPacket(
    std::uint64_t bits, std::uint64_t tag = 86, unsigned ranges = 1, const char* profile = "acoustic_cbor_v1"
)
{
    std::string bytes(512, '\0');
    CborEncoder encoder, root, parts, tl, shape;
    cbor_encoder_init(&encoder, reinterpret_cast<std::uint8_t*>(bytes.data()), bytes.size(), 0);
    cbor_encoder_create_map(&encoder, &root, 3);
    cbor_encode_text_stringz(&root, "format");
    cbor_encode_text_stringz(&root, profile);
    cbor_encode_text_stringz(&root, "runType");
    cbor_encode_text_stringz(&root, "Coherent");
    cbor_encode_text_stringz(&root, "parts");
    cbor_encoder_create_map(&root, &parts, 1);
    cbor_encode_text_stringz(&parts, "tl");
    cbor_encoder_create_map(&parts, &tl, 3);
    cbor_encode_text_stringz(&tl, "status");
    cbor_encode_text_stringz(&tl, "available");
    cbor_encode_text_stringz(&tl, "shape");
    cbor_encoder_create_array(&tl, &shape, 2);
    cbor_encode_uint(&shape, 1);
    cbor_encode_uint(&shape, ranges);
    cbor_encoder_close_container(&tl, &shape);
    cbor_encode_text_stringz(&tl, "values");
    cbor_encode_tag(&tl, tag);
    std::array<std::uint8_t, 8> payload{};
    for (unsigned i = 0; i < 8; ++i)
        payload[i] = static_cast<std::uint8_t>((bits >> (8 * i)) & 255);
    cbor_encode_byte_string(&tl, payload.data(), payload.size());
    cbor_encoder_close_container(&parts, &tl);
    cbor_encoder_close_container(&root, &parts);
    cbor_encoder_close_container(&encoder, &root);
    bytes.resize(cbor_encoder_get_buffer_size(&encoder, reinterpret_cast<const std::uint8_t*>(bytes.data())));
    return bytes;
}
TEST(AcousticResultCbor, IndependentTlUsesActualShapeAndBorrowsTypedPayload)
{
    const auto bytes = ReadFile(FixtureDirectory() / "tl-3x5.cbor");
    const auto result = codec::Decode(bytes);
    ASSERT_EQ(result.parts.size(), 1U);
    const auto* part = result.Find(codec::ResultKind::kTl);
    ASSERT_TRUE(part);
    EXPECT_EQ(part->shape, (std::vector<std::uint32_t>{3, 5}));
    EXPECT_GE(part->values.bytes.data(), bytes.data());
    EXPECT_LT(part->values.bytes.data(), bytes.data() + bytes.size());
    EXPECT_EQ(part->count, 15U);
    for (std::size_t i = 0; i < 15; ++i)
        EXPECT_DOUBLE_EQ(part->values.Read<double>(i), 10 + i);
    EXPECT_THROW(part->values.Read<float>(0), std::invalid_argument);
    EXPECT_THROW(part->values.Read<double>(15), std::invalid_argument);
}
TEST(AcousticResultCbor, IndependentFixturesRejectEveryTruncationAndTrailingBytes)
{
    std::size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(FixtureDirectory())) {
        if (entry.path().extension() != ".cbor")
            continue;
        const auto bytes = ReadFile(entry.path());
        SCOPED_TRACE(entry.path().filename());
        EXPECT_NO_THROW(codec::Decode(bytes));
        for (std::size_t size = 0; size < bytes.size(); ++size)
            EXPECT_THROW(codec::Decode(std::string_view(bytes).substr(0, size)), std::exception) << size;
        EXPECT_THROW(codec::Decode(bytes + "x"), std::exception);
        ++count;
    }
    EXPECT_EQ(count, 7U);
}
TEST(AcousticResultCbor, NamedColumnsPreserveScientificAndMissingValues)
{
    const auto bytes = ReadFile(FixtureDirectory() / "tl-events.cbor");
    const auto result = codec::Decode(bytes);
    const auto* part = result.Find(codec::ResultKind::kEvents);
    ASSERT_TRUE(part);
    const auto& block = part->blocks.at(0);
    EXPECT_EQ(block.Column("frequencyIndex").Read<std::int32_t>(0), -1);
    EXPECT_EQ(block.Column("boundaryMediumValid").Read<std::uint8_t>(0), 0);
    EXPECT_TRUE(std::isnan(block.Column("boundaryCpMps").Read<double>(0)));
    EXPECT_DOUBLE_EQ(block.Column("rayP1").Read<double>(0), -2.5);
    EXPECT_DOUBLE_EQ(block.Column("rayQ2").Read<double>(0), 3.5);
    EXPECT_THROW(block.Column("absent"), std::invalid_argument);
    const auto eigenBytes = ReadFile(FixtureDirectory() / "eigen-arrivals.cbor");
    const auto eigen = codec::Decode(eigenBytes);
    const auto& point = eigen.Find(codec::ResultKind::kEigenRays)->pointBlocks.at(0);
    EXPECT_DOUBLE_EQ(point.Column("xR").Read<double>(0), 123);
    EXPECT_DOUBLE_EQ(point.Column("tauImag").Read<double>(0), -.001);
    const auto& arrival = eigen.Find(codec::ResultKind::kArrivals)->blocks.at(0);
    EXPECT_TRUE(std::isnan(arrival.Column("srcAzimAngle").Read<float>(0)));
    EXPECT_TRUE(std::isnan(arrival.Column("rcvrAzimAngle").Read<float>(0)));
    EXPECT_DOUBLE_EQ(arrival.Column("delayReal").Read<double>(0), .123);
}
TEST(AcousticResultCbor, ProfileTagAndShapeMustMatchBody)
{
    EXPECT_THROW(codec::Decode(TlPacket(0, 86, 1, "acoustic_raw_v1")), std::invalid_argument);
    EXPECT_THROW(codec::Decode(TlPacket(0, 85)), std::invalid_argument);
    EXPECT_THROW(codec::Decode(TlPacket(0, 86, 2)), std::invalid_argument);
    EXPECT_THROW(codec::Decode(TlPacket(0, 86, 0)), std::invalid_argument);
}
TEST(AcousticResultCbor, TlRejectsNonFiniteAndPreservesFiniteBits)
{
    for (const auto bits : {0x7ff0000000000000ULL, 0xfff0000000000000ULL, 0x7ff0000000000001ULL, 0x7ff8000000000001ULL})
        EXPECT_THROW(codec::Decode(TlPacket(bits)), std::invalid_argument);
    for (const auto bits : {0ULL, 0x8000000000000000ULL, 1ULL, 0x7fefffffffffffffULL}) {
        const auto bytes = TlPacket(bits);
        const auto result = codec::Decode(bytes);
        EXPECT_EQ(std::bit_cast<std::uint64_t>(result.parts[0].values.Read<double>(0)), bits);
    }
}
TEST(AcousticResultCbor, ActualSourcesAndRepeatedGroupEndsNeedNoRequestContext)
{
    const auto bytes = ReadFile(FixtureDirectory() / "rays-actual-source.cbor");
    const auto rays = codec::Decode(bytes);
    EXPECT_EQ(rays.parts.front().sourceCount, 3U);
    EXPECT_THROW(rays.parts.front().EndAt(rays.parts.front().groupCount), std::invalid_argument);
    const auto collisionBytes = ReadFile(FixtureDirectory() / "collisions.cbor");
    const auto collision = codec::Decode(collisionBytes);
    EXPECT_EQ(collision.parts.front().groupCount, 2U);
    EXPECT_EQ(collision.parts.front().EndAt(0), collision.parts.front().EndAt(1));
}
}  // namespace

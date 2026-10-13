#include "prepared_field/FieldWireFormat.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace dcp::prepared_field {
namespace {

constexpr std::uint16_t kWireVersion = 1;
constexpr std::uint16_t kScalarBinary64 = 1;
constexpr std::size_t kScalarSize = 8;
static_assert(
    sizeof(double) == kScalarSize && std::numeric_limits<double>::is_iec559, "BTL1 需要 IEEE754 binary64 double"
);

void WriteUnsigned(std::string& bytes, std::size_t offset, std::uint64_t value, std::size_t width)
{
    for (std::size_t index = 0; index < width; ++index) {
        bytes[offset + index] = static_cast<char>(value & 0xffU);
        value >>= 8U;
    }
}

std::uint64_t ReadUnsigned(std::string_view bytes, std::size_t offset, std::size_t width)
{
    std::uint64_t value = 0;
    for (std::size_t index = 0; index < width; ++index) {
        value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (index * 8U);
    }
    return value;
}

std::variant<std::size_t, FieldWireFailure> FieldSize(
    std::uint32_t depthCount, std::uint32_t rangeCount, std::uint32_t numThreads, std::size_t maxBytes
)
{
    if (depthCount == 0 || rangeCount == 0 || numThreads == 0) {
        return FieldWireFailure{FieldWireFailureCode::kInvalidArgument, "BTL1 维度及实际线程数必须为正"};
    }
    const auto cells = static_cast<std::uint64_t>(depthCount) * rangeCount;
    if (cells > kMaxFieldCells) {
        return FieldWireFailure{FieldWireFailureCode::kCapacity, "BTL1 网格超过单场单元数上限"};
    }
    const auto totalBytes = kFieldHeaderSize + static_cast<std::size_t>(cells) * kScalarSize;
    if (totalBytes > std::min(maxBytes, kMaxFieldResultBytes)) {
        return FieldWireFailure{FieldWireFailureCode::kCapacity, "BTL1 完整正文超过结果字节额度"};
    }
    return totalBytes;
}

}  // namespace

std::variant<std::string, FieldWireFailure> FieldWireFormat::Encode(
    const FastAcousticResult& result, std::size_t maxBytes
)
{
    const auto size = FieldSize(result.NRz, result.NRr, result.NumThreads, maxBytes);
    if (const auto* failure = std::get_if<FieldWireFailure>(&size)) {
        return *failure;
    }
    const auto totalBytes = std::get<std::size_t>(size);
    if (result.TLout.size() != (totalBytes - kFieldHeaderSize) / kScalarSize) {
        return FieldWireFailure{FieldWireFailureCode::kInvalidArgument, "BTL1 TLout 长度与网格维度不一致"};
    }
    if (!std::all_of(result.TLout.begin(), result.TLout.end(), [](double value) { return std::isfinite(value); })) {
        return FieldWireFailure{FieldWireFailureCode::kInvalidArgument, "BTL1 TLout 含非有限数值"};
    }
    std::string bytes(totalBytes, '\0');
    bytes.replace(0, 4, "BTL1");
    WriteUnsigned(bytes, 4, kWireVersion, 2);
    WriteUnsigned(bytes, 6, kFieldHeaderSize, 2);
    WriteUnsigned(bytes, 8, result.NRz, 4);
    WriteUnsigned(bytes, 12, result.NRr, 4);
    WriteUnsigned(bytes, 16, result.NumThreads, 4);
    WriteUnsigned(bytes, 20, kScalarBinary64, 2);
    WriteUnsigned(bytes, 22, 0, 2);
    WriteUnsigned(bytes, 24, totalBytes - kFieldHeaderSize, 8);
    for (std::size_t index = 0; index < result.TLout.size(); ++index) {
        std::uint64_t bits = 0;
        std::memcpy(&bits, &result.TLout[index], kScalarSize);
        WriteUnsigned(bytes, kFieldHeaderSize + index * kScalarSize, bits, kScalarSize);
    }
    return bytes;
}

std::variant<FastAcousticResult, FieldWireFailure> FieldWireFormat::Decode(std::string_view bytes, std::size_t maxBytes)
{
    if (bytes.size() > std::min(maxBytes, kMaxFieldResultBytes)) {
        return FieldWireFailure{FieldWireFailureCode::kCapacity, "BTL1 完整正文超过结果字节额度"};
    }
    if (bytes.size() < kFieldHeaderSize || bytes.substr(0, 4) != "BTL1" || ReadUnsigned(bytes, 4, 2) != kWireVersion ||
        ReadUnsigned(bytes, 6, 2) != kFieldHeaderSize || ReadUnsigned(bytes, 20, 2) != kScalarBinary64 ||
        ReadUnsigned(bytes, 22, 2) != 0) {
        return FieldWireFailure{FieldWireFailureCode::kInvalidArgument, "BTL1 头不完整或版本、格式、保留位无效"};
    }
    FastAcousticResult result;
    result.NRz = static_cast<std::uint32_t>(ReadUnsigned(bytes, 8, 4));
    result.NRr = static_cast<std::uint32_t>(ReadUnsigned(bytes, 12, 4));
    result.NumThreads = static_cast<std::uint32_t>(ReadUnsigned(bytes, 16, 4));
    const auto size = FieldSize(result.NRz, result.NRr, result.NumThreads, maxBytes);
    if (const auto* failure = std::get_if<FieldWireFailure>(&size)) {
        return *failure;
    }
    const auto totalBytes = std::get<std::size_t>(size);
    if (bytes.size() != totalBytes || ReadUnsigned(bytes, 24, 8) != totalBytes - kFieldHeaderSize) {
        return FieldWireFailure{FieldWireFailureCode::kInvalidArgument, "BTL1 长度、PayloadBytes 与网格维度不一致"};
    }
    result.TLout.resize((totalBytes - kFieldHeaderSize) / kScalarSize);
    for (std::size_t index = 0; index < result.TLout.size(); ++index) {
        const auto bits = ReadUnsigned(bytes, kFieldHeaderSize + index * kScalarSize, kScalarSize);
        std::memcpy(&result.TLout[index], &bits, kScalarSize);
        if (!std::isfinite(result.TLout[index])) {
            return FieldWireFailure{FieldWireFailureCode::kInvalidArgument, "BTL1 TLout 含非有限数值"};
        }
    }
    return result;
}

}  // namespace dcp::prepared_field

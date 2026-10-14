#include "FastAcousticResult.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace dcp::fast_acoustic {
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

std::variant<std::size_t, FastAcousticEncodingFailure> FieldSize(
    std::uint32_t depthCount, std::uint32_t rangeCount, std::uint32_t numThreads, std::size_t maxBytes
)
{
    if (depthCount == 0 || rangeCount == 0 || numThreads == 0) {
        return FastAcousticEncodingFailure{
            FastAcousticEncodingFailureCode::kInvalidArgument, "BTL1 维度及实际线程数必须为正"
        };
    }
    const auto cells = static_cast<std::uint64_t>(depthCount) * rangeCount;
    if (cells > kMaxFieldCells) {
        return FastAcousticEncodingFailure{FastAcousticEncodingFailureCode::kCapacity, "BTL1 网格超过单场单元数上限"};
    }
    const auto totalBytes = kFieldHeaderSize + static_cast<std::size_t>(cells) * kScalarSize;
    if (totalBytes > std::min(maxBytes, kMaxFieldResultBytes)) {
        return FastAcousticEncodingFailure{FastAcousticEncodingFailureCode::kCapacity, "BTL1 完整正文超过结果字节额度"};
    }
    return totalBytes;
}

}  // namespace

std::variant<std::string, FastAcousticEncodingFailure> EncodeFastAcousticResult(
    const FastAcousticResult& result, std::size_t maxBytes
)
{
    const auto size = FieldSize(result.NRz, result.NRr, result.NumThreads, maxBytes);
    if (const auto* failure = std::get_if<FastAcousticEncodingFailure>(&size)) {
        return *failure;
    }
    const auto totalBytes = std::get<std::size_t>(size);
    if (result.TLout.size() != (totalBytes - kFieldHeaderSize) / kScalarSize) {
        return FastAcousticEncodingFailure{
            FastAcousticEncodingFailureCode::kInvalidArgument, "BTL1 TLout 长度与网格维度不一致"
        };
    }
    if (!std::all_of(result.TLout.begin(), result.TLout.end(), [](double value) { return std::isfinite(value); })) {
        return FastAcousticEncodingFailure{
            FastAcousticEncodingFailureCode::kInvalidArgument, "BTL1 TLout 含非有限数值"
        };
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

}  // namespace dcp::fast_acoustic

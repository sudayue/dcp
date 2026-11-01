#include "DcpFastAcoustic.h"

#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "AcousticHttpBridge.h"

namespace {
constexpr std::string_view kFieldMagic = "BTL1";
constexpr std::size_t kDepthCountOffset = kFieldMagic.size();
constexpr std::size_t kRangeCountOffset = kDepthCountOffset + sizeof(std::uint32_t);
constexpr std::size_t kHeaderBytes = kRangeCountOffset + sizeof(std::uint32_t);
constexpr std::size_t kScalarBytes = sizeof(double);
constexpr std::size_t kMaxFieldCells = 4000000;
constexpr std::size_t kMaxInputBytes = 60 * 1024 * 1024;
constexpr std::size_t kMaxResultBytes = 32 * 1024 * 1024;
constexpr std::size_t kMaxErrorBytes = 64 * 1024;

// 线上 TL 使用 IEEE754 的 64 位表示；编译时分别检查本机 double 的宽度和浮点表示。
static_assert(sizeof(double) == sizeof(std::uint64_t), "BTL1：double 必须为 64 位");
static_assert(std::numeric_limits<double>::is_iec559, "BTL1：double 必须采用 IEEE754 浮点表示");

struct TlGrid
{
    std::uint32_t depthCount;
    std::uint32_t rangeCount;
};

bool IsLittleEndian()
{
    const std::uint16_t byteOrder = 1;
    return *reinterpret_cast<const unsigned char*>(&byteOrder) == 1;
}

// 调用方先确认固定头完整；协议按小端显式读取，不依赖 C++ 结构体布局。
std::uint32_t ReadUint32LittleEndian(std::string_view bytes, std::size_t offset)
{
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < sizeof(value); ++index) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + index])) << (8 * index);
    }
    return value;
}

// 调用方先确认完整数据区；memcpy 允许正文未按 double 对齐，且不违反类型别名规则。
double ReadBinary64LittleEndian(std::string_view bytes, std::size_t offset)
{
    if (IsLittleEndian()) {
        double value;
        std::memcpy(&value, bytes.data() + offset, sizeof(value));
        return value;
    }
    std::uint64_t bits = 0;
    for (std::size_t index = 0; index < kScalarBytes; ++index) {
        bits |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (8 * index);
    }
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

/**
 * @brief 校验 BTL1 结构及请求网格后回填 tlOut；失败时抛异常且不改输出，数值有效性由服务端保证。
 * @param tlOut 调用者按请求网格分配的可写缓冲区，不得与 bytes 重叠。
 * @return 已交付 TL 场的两个网格维度。
 */
TlGrid DecodeBtl1Field(
    std::string_view bytes, std::size_t expectedDepthCount, std::size_t expectedRangeCount, double* tlOut
)
{
    if (bytes.size() < kHeaderBytes) {
        throw std::runtime_error("DCP：BTL1 头部不足 12 字节");
    }
    if (bytes.substr(0, kFieldMagic.size()) != kFieldMagic) {
        throw std::runtime_error("DCP：BTL1 格式标识无效");
    }
    const TlGrid grid{
        ReadUint32LittleEndian(bytes, kDepthCountOffset), ReadUint32LittleEndian(bytes, kRangeCountOffset)
    };
    if (grid.depthCount == 0 || grid.rangeCount == 0) {
        throw std::runtime_error("DCP：BTL1 网格维度必须为正");
    }
    const auto cells = static_cast<std::uint64_t>(grid.depthCount) * grid.rangeCount;
    if (cells > kMaxFieldCells || bytes.size() > kMaxResultBytes) {
        throw std::length_error("DCP：BTL1 网格或结果超过容量上限");
    }
    const auto cellCount = static_cast<std::size_t>(cells);
    const auto scalarBytes = cellCount * kScalarBytes;
    const auto expectedBytes = kHeaderBytes + scalarBytes;
    if (bytes.size() != expectedBytes) {
        throw std::runtime_error("DCP：BTL1 正文长度与网格不一致");
    }
    if (grid.depthCount != expectedDepthCount || grid.rangeCount != expectedRangeCount) {
        throw std::runtime_error("DCP：BTL1 返回网格与请求不一致");
    }
    // 服务端负责数值兜底与有限值校验；客户端只检查结构，小端数据整块交付。
    if (IsLittleEndian()) {
        std::memcpy(tlOut, bytes.data() + kHeaderBytes, scalarBytes);
    } else {
        for (std::size_t index = 0; index < cellCount; ++index) {
            tlOut[index] = ReadBinary64LittleEndian(bytes, kHeaderBytes + index * kScalarBytes);
        }
    }
    return grid;
}
}  // namespace

size_t DcpFastAcoustic(const char* inputJson, double* tlOut, int& depthCount, int& rangeCount, int outputMode)
{
    if (!inputJson || !tlOut || outputMode != 0) {
        throw std::invalid_argument("DCP：需要 JSON 文件、TL 缓冲区及 outputMode=0");
    }
    std::ifstream file(inputJson);
    if (!file) {
        throw std::runtime_error("DCP：无法打开物理 JSON 文件");
    }
    const auto config = nlohmann::json::parse(file);
    const auto runType = config.value("RunType", std::string("Coherent"));
    if (config.value("ModelCode", 14) == 19 || config.value("ModelCode", 14) == 20 ||
        (config.contains("LocalTL") && config.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop") ||
        (runType != "Coherent" && runType != "Incoherent" && runType != "SemiCoherent")) {
        throw std::invalid_argument("DCP：远程入口仅支持 Bellhop TL");
    }
    const auto axisCount = [&](const char* axis, const char* count) -> std::size_t {
        const auto& value = config.at(axis);
        const auto size =
            value.is_array() ? static_cast<std::int64_t>(value.size()) : value.at(count).get<std::int64_t>();
        if (size <= 0 || static_cast<std::uint64_t>(size) > kMaxFieldCells) {
            throw std::invalid_argument("DCP：接收网格数量无效");
        }
        return static_cast<std::size_t>(size);
    };
    const auto depths = axisCount("RecvDepth", "NRz");
    const auto ranges = axisCount("RecvRange", "NRr");
    if (depths > kMaxFieldCells / ranges) {
        throw std::length_error("DCP：接收网格超过 400 万个 TL 值");
    }
    const auto body = config.dump();
    if (body.size() > kMaxInputBytes) {
        throw std::length_error("DCP：请求正文超过 60 MiB");
    }
    acoustic_http_bridge::HttpRequestOptions options;
    options.url = "http://127.0.0.1:8710/api/dcp/v4/plugins/dcp.acoustic/calculate";
    options.headers = {"Accept: application/octet-stream"};
    options.maxResponseBytes = kMaxResultBytes;
    options.maxErrorResponseBytes = kMaxErrorBytes;
    const auto response = acoustic_http_bridge::post_json(options, body);
    if (!response.transportOk) {
        throw std::runtime_error("DCP：HTTP 调用失败：" + response.error);
    }
    if (response.statusCode != 200) {
        throw std::runtime_error("DCP：HTTP " + std::to_string(response.statusCode) + "：" + response.body);
    }
    std::size_t contentTypes = 0;
    std::size_t contentLengths = 0;
    std::size_t chunkedHeaders = 0;
    for (const auto& header : response.headers) {
        if (boost::beast::iequals(header.first, "Content-Type")) {
            ++contentTypes;
            if (header.second != "application/octet-stream") {
                throw std::runtime_error("DCP：响应媒体类型无效");
            }
        }
        contentLengths += boost::beast::iequals(header.first, "Content-Length");
        if (boost::beast::iequals(header.first, "Transfer-Encoding")) {
            if (!boost::beast::iequals(header.second, "chunked")) {
                throw std::runtime_error("DCP：响应分帧编码无效");
            }
            ++chunkedHeaders;
        }
        if (boost::beast::iequals(header.first, "Content-Encoding")) {
            throw std::runtime_error("DCP：响应编码无效");
        }
    }
    if (contentTypes != 1 ||
        !((contentLengths == 1 && chunkedHeaders == 0) || (contentLengths == 0 && chunkedHeaders == 1))) {
        throw std::runtime_error("DCP：响应缺少唯一类型或长度头");
    }
    const auto grid = DecodeBtl1Field(response.body, depths, ranges, tlOut);
    depthCount = static_cast<int>(grid.depthCount);
    rangeCount = static_cast<int>(grid.rangeCount);
    return 0;
}

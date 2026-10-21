#include "DcpFastAcoustic.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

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

struct TlField
{
    std::uint32_t depthCount;
    std::uint32_t rangeCount;
    std::vector<double> values;  // 单位 dB，索引为 depthIndex * rangeCount + rangeIndex。
};

// 调用方先确认固定头完整；协议按小端显式读取，不依赖 C++ 结构体布局。
std::uint32_t ReadUint32LittleEndian(std::string_view bytes, std::size_t offset)
{
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < sizeof(value); ++index) {
        value |= static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[offset + index])) << (8 * index);
    }
    return value;
}

// 调用方先确认完整数据区；memcpy 仅用于已还原位模式的整数与 double 之间转换。
double ReadBinary64LittleEndian(std::string_view bytes, std::size_t offset)
{
    std::uint64_t bits = 0;
    for (std::size_t index = 0; index < kScalarBytes; ++index) {
        bits |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (8 * index);
    }
    double value;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

/** @brief 解码完整 BTL1 场并核对请求网格；格式、容量或数值无效时抛异常，不交付部分结果。 */
TlField DecodeBtl1Field(std::string_view bytes, std::size_t expectedDepthCount, std::size_t expectedRangeCount)
{
    if (bytes.size() < kHeaderBytes) {
        throw std::runtime_error("DCP：BTL1 头部不足 12 字节");
    }
    if (bytes.substr(0, kFieldMagic.size()) != kFieldMagic) {
        throw std::runtime_error("DCP：BTL1 格式标识无效");
    }
    TlField field{
        ReadUint32LittleEndian(bytes, kDepthCountOffset), ReadUint32LittleEndian(bytes, kRangeCountOffset), {}
    };
    if (field.depthCount == 0 || field.rangeCount == 0) {
        throw std::runtime_error("DCP：BTL1 网格维度必须为正");
    }
    const auto cells = static_cast<std::uint64_t>(field.depthCount) * field.rangeCount;
    if (cells > kMaxFieldCells || bytes.size() > kMaxResultBytes) {
        throw std::length_error("DCP：BTL1 网格或结果超过容量上限");
    }
    const auto expectedBytes = kHeaderBytes + static_cast<std::size_t>(cells) * kScalarBytes;
    if (bytes.size() != expectedBytes) {
        throw std::runtime_error("DCP：BTL1 正文长度与网格不一致");
    }
    if (field.depthCount != expectedDepthCount || field.rangeCount != expectedRangeCount) {
        throw std::runtime_error("DCP：BTL1 返回网格与请求不一致");
    }
    field.values.resize(static_cast<std::size_t>(cells));
    for (std::size_t index = 0; index < field.values.size(); ++index) {
        const auto value = ReadBinary64LittleEndian(bytes, kHeaderBytes + index * kScalarBytes);
        if (!std::isfinite(value)) {
            throw std::runtime_error("DCP：BTL1 TL 包含非有限数值");
        }
        field.values[index] = value;
    }
    return field;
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
    for (const auto& header : response.headers) {
        if (boost::beast::iequals(header.first, "Content-Type")) {
            ++contentTypes;
            if (header.second != "application/octet-stream") {
                throw std::runtime_error("DCP：响应媒体类型无效");
            }
        }
        contentLengths += boost::beast::iequals(header.first, "Content-Length");
        if (boost::beast::iequals(header.first, "Transfer-Encoding") ||
            boost::beast::iequals(header.first, "Content-Encoding")) {
            throw std::runtime_error("DCP：响应编码无效");
        }
    }
    if (contentTypes != 1 || contentLengths != 1) {
        throw std::runtime_error("DCP：响应缺少唯一类型或长度头");
    }
    const auto field = DecodeBtl1Field(response.body, depths, ranges);
    // 调用者须按同一 JSON 网格分配容量。全部成功后再交付，失败不改输出。
    std::copy(field.values.begin(), field.values.end(), tlOut);
    depthCount = static_cast<int>(field.depthCount);
    rangeCount = static_cast<int>(field.rangeCount);
    return 0;
}

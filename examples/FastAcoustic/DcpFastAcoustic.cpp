#include "DcpFastAcoustic.h"

#include <cstdint>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "AcousticHttpBridge.h"
#include "AcousticResultCbor.h"

namespace {
namespace format = fast_acoustic_result;
constexpr std::size_t kMaxInputBytes = 60 * 1024 * 1024;
constexpr std::size_t kMaxResultBytes = format::kMaxResultBytes;
constexpr std::size_t kMaxErrorBytes = 64 * 1024;

struct TlGrid
{
    std::uint32_t depthCount;
    std::uint32_t rangeCount;
};

/** @brief 按实际请求完整校验后才回填；任意失败均保持调用者输出不变。 */
TlGrid DecodeTlField(std::string_view bytes, std::size_t capacity, double* tlOut)
{
    const auto result = format::Decode(bytes);
    const auto* field = result.Find(format::ResultKind::kTl);
    if (!field || field->status != format::ResultStatus::kAvailable) {
        throw std::runtime_error("DCP：没有可用 TL 场");
    }
    if (field->count > capacity) {
        throw std::length_error("DCP：实际 TL 场超过调用者缓冲区");
    }
    // 完整解码和容量核对成功后才回填；shape由响应自身提供。
    for (std::size_t i = 0; i < field->count; ++i) {
        tlOut[i] = field->values.Read<double>(i);
    }
    return {field->shape[0], field->shape[1]};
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
    // 此旧指针API没有容量参数，以调用者显式请求网格确定可写容量。
    const auto axisCount = [](const nlohmann::json& axis, const char* countName) -> std::size_t {
        if (axis.is_array())
            return axis.size();
        const auto& count = axis.at(countName);
        // 这里声明调用者指针容量，不能用浮点截断或负数窄化推导可写范围。
        if (!count.is_number_integer() || count <= 0 || count > std::numeric_limits<int>::max())
            throw std::invalid_argument("DCP：缓冲区网格数量必须为正整数");
        return count.get<std::size_t>();
    };
    const auto requestedDepths = axisCount(config.at("RecvDepth"), "NRz");
    const auto requestedRanges = axisCount(config.at("RecvRange"), "NRr");
    if (requestedRanges == 0 || requestedDepths == 0 ||
        requestedDepths > kMaxResultBytes / sizeof(double) / requestedRanges) {
        throw std::length_error("DCP：接收 TL 网格为空或超过结果字节额度");
    }
    const auto capacity = static_cast<std::size_t>(requestedDepths) * requestedRanges;
    const auto body = config.dump();
    if (body.size() > kMaxInputBytes) {
        throw std::length_error("DCP：请求正文超过 60 MiB");
    }
    acoustic_http_bridge::HttpRequestOptions options;
    options.url = "http://127.0.0.1:8710/api/dcp/v4/plugins/dcp.acoustic/calculate";
    options.headers = {"Accept: application/cbor"};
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
            if (header.second != "application/cbor") {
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
    const bool hasContentLength = contentLengths == 1 && chunkedHeaders == 0;
    const bool hasChunkedEncoding = contentLengths == 0 && chunkedHeaders == 1;
    if (contentTypes != 1 || !(hasContentLength || hasChunkedEncoding)) {
        throw std::runtime_error("DCP：响应缺少唯一类型或长度头");
    }
    const auto grid = DecodeTlField(response.body, capacity, tlOut);
    depthCount = static_cast<int>(grid.depthCount);
    rangeCount = static_cast<int>(grid.rangeCount);
    return 0;
}

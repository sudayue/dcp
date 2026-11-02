#include "DcpFastAcoustic.h"

#include <bit>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include <nlohmann/json.hpp>

#include "AcousticHttpBridge.h"
#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"

namespace {
namespace format = dcp::fast_acoustic_result;
constexpr std::size_t kMaxInputBytes = 60 * 1024 * 1024;
constexpr std::size_t kMaxResultBytes = format::kMaxResultBytes;
constexpr std::size_t kMaxErrorBytes = 64 * 1024;

struct TlGrid
{
    std::uint32_t depthCount;
    std::uint32_t rangeCount;
};

/** @brief 按实际请求完整校验后才回填；任意失败均保持调用者输出不变。 */
TlGrid DecodeTlField(std::string_view bytes, const format::RequestContext& context, double* tlOut)
{
    const auto result = format::Decode(bytes, context);
    const auto* field = result.Find(format::ResultKind::kTl);
    if (!field || field->status != format::ResultStatus::kAvailable) {
        throw std::runtime_error("DCP：没有可用 TL 场");
    }
    // Decode已校验全部所选结果和有限TL；最后回填，不构建中间数值数组。
    if constexpr (std::endian::native == std::endian::little) {
        std::memcpy(tlOut, field->values.data(), field->values.size());
    } else {
        for (std::size_t i = 0; i < field->count; ++i) {
            tlOut[i] = format::ReadScalar<double>(field->values, i * sizeof(double));
        }
    }
    return {context.depthCount, context.rangeCount};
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
        if (size <= 0 || size > std::numeric_limits<int>::max()) {
            throw std::invalid_argument("DCP：接收网格数量无效");
        }
        return static_cast<std::size_t>(size);
    };
    const auto depths = axisCount("RecvDepth", "NRz");
    const auto ranges = axisCount("RecvRange", "NRr");
    if (depths > kMaxResultBytes / sizeof(double) / ranges) {
        throw std::length_error("DCP：接收 TL 网格超过结果字节额度");
    }
    const auto context = format::ReadRequestContext(config);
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
    const auto grid = DecodeTlField(response.body, context, tlOut);
    depthCount = static_cast<int>(grid.depthCount);
    rangeCount = static_cast<int>(grid.rangeCount);
    return 0;
}

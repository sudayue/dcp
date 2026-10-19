#include "DcpFastAcoustic.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "AcousticHttpBridge.h"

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
        if (size <= 0 || size > 4000000) {
            throw std::invalid_argument("DCP：接收网格数量无效");
        }
        return static_cast<std::size_t>(size);
    };
    const auto depths = axisCount("RecvDepth", "NRz");
    const auto ranges = axisCount("RecvRange", "NRr");
    if (depths > 4000000 / ranges) {
        throw std::length_error("DCP：接收网格超过 400 万个 TL 值");
    }
    const auto body = config.dump();
    if (body.size() > 60 * 1024 * 1024) {
        throw std::length_error("DCP：请求正文超过 60 MiB");
    }
    acoustic_http_bridge::HttpRequestOptions options;
    options.url = "http://127.0.0.1:8710/api/dcp/v4/plugins/dcp.acoustic/calculate";
    options.headers = {"Accept: application/octet-stream"};
    options.maxResponseBytes = 32 * 1024 * 1024;
    options.maxErrorResponseBytes = 64 * 1024;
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
    const auto& bytes = response.body;
    const auto readUnsigned = [&](std::size_t offset, std::size_t width) {
        std::uint64_t value = 0;
        for (std::size_t index = 0; index < width; ++index) {
            value |= static_cast<std::uint64_t>(static_cast<unsigned char>(bytes[offset + index])) << (8 * index);
        }
        return value;
    };
    // 独立消费者按 BTL1 线上布局读取；完整长度先于下标访问，不能强转 C++ 结构体。
    constexpr std::size_t kHeaderBytes = 32;
    constexpr std::size_t kScalarBytes = 8;
    const auto expectedPayloadBytes = depths * ranges * kScalarBytes;
    if (bytes.size() != kHeaderBytes + expectedPayloadBytes || bytes.compare(0, 4, "BTL1") != 0) {
        throw std::runtime_error("DCP：BTL1 格式、网格或长度无效");
    }
    const auto version = readUnsigned(4, 2);
    const auto headerBytes = readUnsigned(6, 2);
    const auto responseDepths = readUnsigned(8, 4);
    const auto responseRanges = readUnsigned(12, 4);
    const auto actualThreads = readUnsigned(16, 4);
    const auto scalarType = readUnsigned(20, 2);
    const auto flags = readUnsigned(22, 2);
    const auto payloadBytes = readUnsigned(24, 8);
    if (version != 1 || headerBytes != kHeaderBytes || scalarType != 1 || flags != 0) {
        throw std::runtime_error("DCP：BTL1 格式、网格或长度无效");
    }
    if (responseDepths != depths || responseRanges != ranges || actualThreads < 1 || actualThreads > 8 ||
        payloadBytes != expectedPayloadBytes) {
        throw std::runtime_error("DCP：BTL1 格式、网格或长度无效");
    }
    static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559, "BTL1 需要 IEEE754 binary64");
    std::vector<double> field(depths * ranges);
    for (std::size_t index = 0; index < field.size(); ++index) {
        const auto bits = readUnsigned(kHeaderBytes + index * kScalarBytes, kScalarBytes);
        std::memcpy(&field[index], &bits, sizeof(double));
        if (!std::isfinite(field[index])) {
            throw std::runtime_error("DCP：TL 包含非有限数值");
        }
    }
    // 调用者须按同一 JSON 网格分配容量。全部成功后再交付，失败不改输出。
    std::copy(field.begin(), field.end(), tlOut);
    depthCount = static_cast<int>(depths);
    rangeCount = static_cast<int>(ranges);
    return 0;
}

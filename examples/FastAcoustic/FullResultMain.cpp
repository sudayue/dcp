#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::cerr << "用法：声学结果解码器 <二进制文件> <实际请求JSON>\n";
        return 2;
    }
    try {
        std::ifstream stream(argv[1], std::ios::binary);
        std::ifstream request(argv[2]);
        if (!stream || !request) {
            throw std::runtime_error("无法打开结果或关联请求");
        }
        const std::string bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        namespace format = dcp::fast_acoustic_result;
        const auto context = format::ReadRequestContext(nlohmann::json::parse(request));
        const auto result = format::Decode(bytes, context);
        nlohmann::json selected = nlohmann::json::array();
        for (const auto kind : context.parts) {
            selected.push_back(static_cast<std::uint16_t>(kind));
        }
        nlohmann::json summary{
            {"format", "acoustic_raw_v1"},
            {"context",
             {{"mode", static_cast<std::uint32_t>(context.mode)},
              {"modeName", format::ModeName(context.mode)},
              {"frequencyCount", context.frequencyCount},
              {"depthCount", context.depthCount},
              {"rangeCount", context.rangeCount},
              {"selected", std::move(selected)}}},
            {"parts", nlohmann::json::array()}
        };
        for (const auto& part : result.parts) {
            summary["parts"].push_back(
                {{"kind", static_cast<std::uint16_t>(part.kind)},
                 {"status", static_cast<std::uint16_t>(part.status)},
                 {"count", part.count},
                 {"payloadBytes", part.body.size()}}
            );
        }
        std::cout << summary.dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

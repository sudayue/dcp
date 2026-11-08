#include <fstream>
#include <iostream>
#include <iterator>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "AcousticResultCbor.h"

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "用法：声学结果解码器 <CBOR文件>\n";
        return 2;
    }
    try {
        std::ifstream stream(argv[1], std::ios::binary);
        if (!stream)
            throw std::runtime_error("无法打开CBOR结果");
        const std::string bytes{std::istreambuf_iterator<char>(stream), {}};
        namespace result = fast_acoustic_result;
        const auto decoded = result::Decode(bytes);
        nlohmann::json summary{
            {"format", "acoustic_cbor_v1"}, {"runType", decoded.runType}, {"parts", nlohmann::json::array()}
        };
        for (const auto& part : decoded.parts) {
            std::string status = "available";
            if (part.status == result::ResultStatus::kNotComputed)
                status = "not_computed";
            else if (part.status == result::ResultStatus::kNotRetained)
                status = "not_retained";
            nlohmann::json value{{"name", result::KindName(part.kind)}, {"status", status}, {"count", part.count}};
            if (!part.shape.empty())
                value["shape"] = part.shape;
            summary["parts"].push_back(std::move(value));
        }
        std::cout << summary.dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

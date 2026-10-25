#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

#include "AcousticResultCodec.h"

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::cerr << "用法：完整声学结果解码器 <BAC1文件>\n";
        return 2;
    }
    try {
        std::ifstream stream(argv[1], std::ios::binary);
        if (!stream)
            throw std::runtime_error("无法打开 BAC1 文件");
        const std::string bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
        const auto result = dcp::fast_acoustic_result::Decode(bytes);
        nlohmann::json summary{{"format", "BAC1"}, {"blocks", nlohmann::json::array()}};
        for (const auto& block : result.blocks) {
            nlohmann::json columns = nlohmann::json::object();
            for (const auto& column : block.columns) {
                const auto count = std::visit([](const auto& values) { return values.size(); }, column.values);
                columns[column.name] = {
                    {"scalar_type", column.values.index() + 1}, {"shape", column.dimensions}, {"count", count}
                };
            }
            summary["blocks"].push_back(
                {{"type", static_cast<std::uint32_t>(block.type)},
                 {"metadata", block.metadata},
                 {"columns", std::move(columns)}}
            );
        }
        std::cout << summary.dump() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

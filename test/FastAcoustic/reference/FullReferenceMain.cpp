#include <chrono>
#include <fstream>
#include <iostream>
#include <string>
#include <variant>

#include <nlohmann/json.hpp>

#include "AcousticExecutor.h"

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4) {
        std::cerr << "用法：串行声学参考工具 <输入JSON> <输出文件> [binary|json]\n";
        return 2;
    }
    try {
        std::ifstream stream(argv[1]);
        auto input = nlohmann::json::parse(stream);
        dcp::fast_acoustic_plugin::AcousticExecutor executor(1);
        dcp::fast_acoustic_plugin::AcousticExecutionOptions options;
        if (argc == 4) {
            const std::string format(argv[3]);
            if (format == "json")
                options.outputEncoding = dcp::fast_acoustic_plugin::AcousticResultEncoding::kJson;
            else if (format != "binary")
                throw std::invalid_argument("参考结果表示必须为binary或json");
        }
        auto result = executor.Execute(std::move(input), options);
        if (const auto* failure = std::get_if<dcp::fast_acoustic_plugin::AcousticExecutionFailure>(&result.value)) {
            throw std::runtime_error(failure->message);
        }
        const auto bytes = std::get<std::string>(std::move(result.value));
        if (!executor.DrainUntil(std::chrono::steady_clock::now() + std::chrono::seconds(5))) {
            throw std::runtime_error("串行参考求解池未能排空");
        }
        std::ofstream output(argv[2], std::ios::binary);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!output) {
            throw std::runtime_error("无法写出完整参考结果");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

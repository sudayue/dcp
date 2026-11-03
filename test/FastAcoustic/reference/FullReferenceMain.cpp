#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "AcousticExecutor.h"

int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4) {
        std::cerr << "用法：串行声学参考工具 <输入JSON> <输出文件> [binary]\n";
        return 2;
    }
    try {
        if (argc == 4 && std::string(argv[3]) != "binary")
            throw std::invalid_argument("参考工具仅支持 binary 结果");
        std::ifstream stream(argv[1]);
        auto input = nlohmann::json::parse(stream);
        dcp::fast_acoustic_plugin::AcousticExecutor executor(1);
        auto result = executor.Execute(std::move(input), {});
        if (!result.outcome.IsSucceeded()) {
            throw std::runtime_error(result.outcome.message);
        }
        const auto bytes = std::move(result.outcome).TakeResultData();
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

#include <fstream>
#include <iostream>
#include <limits>
#include <string>

#include "AcousticResultCodec.h"
#include "FastAcoustic.h"
#include "ThreadPool.h"

int main(int argc, char** argv)
{
    if (argc != 3)
        return 2;
    try {
        std::ifstream stream(argv[1]);
        auto input = nlohmann::json::parse(stream);
        input["NumThreads"] = 1;
        ThreadPool pool(1);
        FastAcousticResult result;
        std::string message;
        if (FastAcousticRun(input, pool, result, message) != FastAcousticStatus::kSucceeded)
            throw std::runtime_error(message);
        const auto bytes = dcp::fast_acoustic_result::Encode(result, std::numeric_limits<std::size_t>::max());
        std::ofstream output(argv[2], std::ios::binary);
        output.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        if (!output)
            throw std::runtime_error("无法写出完整参考结果");
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

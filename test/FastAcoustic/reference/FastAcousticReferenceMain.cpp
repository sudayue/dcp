#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

#include "FastAcoustic.h"
#include "ThreadPool.h"

namespace {
void WriteLittleEndian(std::ostream& output, std::uint64_t value, int width)
{
    for (int index = 0; index < width; ++index) {
        output.put(static_cast<char>(value & 0xffU));
        value >>= 8U;
    }
}
}  // namespace

int main(int argc, char** argv)
{
    if (argc != 3) {
        std::cerr << "用法：原核参考工具 <输入JSON> <输出BTL1>\n";
        return 2;
    }
    try {
        std::ifstream input(argv[1]);
        nlohmann::json request;
        input >> request;
        ThreadPool pool(1);
        FastAcousticControl control;
        control.deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        FastAcousticLocalResult field;
        std::string message;
        if (FastAcousticLocal(request, pool, control, field, message) != FastAcousticStatus::kSucceeded) {
            std::cerr << message << '\n';
            return 1;
        }
        std::ofstream output(argv[2], std::ios::binary);
        output.write("BTL1", 4);
        WriteLittleEndian(output, 1, 2);
        WriteLittleEndian(output, 32, 2);
        WriteLittleEndian(output, field.NRz, 4);
        WriteLittleEndian(output, field.NRr, 4);
        WriteLittleEndian(output, field.NumThreads, 4);
        WriteLittleEndian(output, 1, 2);
        WriteLittleEndian(output, 0, 2);
        WriteLittleEndian(output, field.TLout.size() * 8U, 8);
        static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559);
        for (double value : field.TLout) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &value, sizeof(bits));
            WriteLittleEndian(output, bits, 8);
        }
        if (!output) {
            throw std::runtime_error("写入原核参考结果失败");
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

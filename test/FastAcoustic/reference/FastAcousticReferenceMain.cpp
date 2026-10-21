#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>

#include "FastAcoustic.h"
#include "ThreadPool.h"

namespace {
constexpr std::string_view kFieldMagic = "BTL1";
static_assert(sizeof(double) == sizeof(std::uint64_t), "BTL1：double 必须为 64 位");
static_assert(std::numeric_limits<double>::is_iec559, "BTL1：double 必须采用 IEEE754 浮点表示");

void WriteUint32LittleEndian(std::ostream& output, std::uint32_t value)
{
    for (std::size_t index = 0; index < sizeof(value); ++index) {
        output.put(static_cast<char>(value & 0xffU));
        value >>= 8U;
    }
}

void WriteBinary64LittleEndian(std::ostream& output, double value)
{
    // 参考工具独立编码 binary64，不复用插件编码器，保留按位数值比较的独立性。
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    for (std::size_t index = 0; index < sizeof(bits); ++index) {
        output.put(static_cast<char>(bits & 0xffU));
        bits >>= 8U;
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
        output.write(kFieldMagic.data(), kFieldMagic.size());
        WriteUint32LittleEndian(output, field.NRz);
        WriteUint32LittleEndian(output, field.NRr);
        for (double value : field.TLout) {
            WriteBinary64LittleEndian(output, value);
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

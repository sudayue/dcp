#include <algorithm>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "DcpFastAcoustic.h"

// 只替代外部任务系统和最终文件消费；真实调用生产 DcpFastAcoustic 及其 HTTP 桥。
int main(int argc, char** argv)
{
    if (argc != 3 && argc != 4) {
        return 2;
    }
    const bool expectFailure = argc == 4 && std::string(argv[3]) == "failure";
    std::ifstream input(argv[1]);
    const auto config = nlohmann::json::parse(input);
    const auto depths = config.at("RecvDepth").at("NRz").get<std::size_t>();
    const auto ranges = config.at("RecvRange").at("NRr").get<std::size_t>();
    if (depths == 0 || ranges == 0 || depths > std::numeric_limits<int>::max() ||
        ranges > std::numeric_limits<int>::max() || depths > (256 * 1024 * 1024 - 80) / sizeof(double) / ranges) {
        return 2;
    }
    const auto cells = depths * ranges;
    std::vector<double> field(cells + 2, -999);
    int actualDepths = -1;
    int actualRanges = -1;
    try {
        const auto code = DcpFastAcoustic(argv[1], field.data(), actualDepths, actualRanges, 0);
        if (expectFailure || code != 0 || actualDepths != static_cast<int>(depths) ||
            actualRanges != static_cast<int>(ranges) || field[cells] != -999 || field[cells + 1] != -999) {
            throw std::runtime_error("外部接口返回码、网格或缓冲尾部不符合约定");
        }
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        const bool unchanged = actualDepths == -1 && actualRanges == -1 &&
                               std::all_of(field.begin(), field.end(), [](double value) { return value == -999; });
        return expectFailure && unchanged ? 0 : 1;
    }
    field.resize(cells);
    std::ofstream output(argv[2]);
    output << nlohmann::json{{"NRz", actualDepths}, {"NRr", actualRanges}, {"TLout", field}};
    return output ? 0 : 1;
}

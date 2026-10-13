#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include <nlohmann/json.hpp>

// 仅声明已冻结原库的函数；统计及首项零规则实际调用原编译对象，不提供数值替身。
extern std::size_t FastAcoustic(
    const char* inputPath, double* result, int& depthCount, int& rangeCount, std::string prefix, std::string direction,
    int mode
);
extern int get_minBZ_int(int* data, std::uint32_t count);
extern double median_TL1D(const double* values, double minimum, double maximum, double resolution, std::size_t count);
extern double standardDeviation(const double* values, std::size_t count, double maximum);

int main(int argc, char** argv)
{
    try {
        if (argc == 3 && std::string(argv[1]) == "--solve-physical") {
            std::ifstream stream(argv[2]);
            nlohmann::json input;
            stream >> input;
            const int expectedDepth = input.at("RecvDepth").at("NRz");
            const int expectedRange = input.at("RecvRange").at("NRr");
            if (expectedDepth <= 0 || expectedRange <= 0 ||
                static_cast<std::size_t>(expectedDepth) * expectedRange > 2000000) {
                throw std::runtime_error("独立原物理探针输出容量无效");
            }
            std::vector<double> field(static_cast<std::size_t>(expectedDepth) * expectedRange);
            int depthCount = 0, rangeCount = 0;
            const auto status = FastAcoustic(argv[2], field.data(), depthCount, rangeCount, "unused", "0", 0);
            if (status != 0 || depthCount != expectedDepth || rangeCount != expectedRange ||
                !std::all_of(field.begin(), field.end(), [](double value) { return std::isfinite(value); })) {
                throw std::runtime_error("原FastAcoustic没有完成预期有限矩阵");
            }
            const double minimum = *std::min_element(field.begin(), field.end());
            const double median = median_TL1D(field.data(), minimum, 160.0, 1.0, field.size());
            const double deviation = standardDeviation(field.data(), field.size(), 160.0);
            const double rounded = 10.0 * std::round((median + 0.75 * deviation) / 10.0);
            const int rays = input.at("Angles").at("NumRays");
            nlohmann::json output{
                {"input", input},
                {"depthCount", depthCount},
                {"rangeCount", rangeCount},
                {"tl", field},
                {"minimum", minimum},
                {"median", median},
                {"sampleStandardDeviation", deviation},
                {"displayThreshold", rounded - (rays < 1000 ? 60.0 : 50.0)}
            };
            std::cout << output.dump(2) << std::endl;
            return 0;
        }
        std::array<int, 3> firstZero{0, 101, 81};
        std::array<int, 3> laterZero{101, 0, 81};
        nlohmann::json output{
            {"firstZero", get_minBZ_int(firstZero.data(), firstZero.size())},
            {"laterZero", get_minBZ_int(laterZero.data(), laterZero.size())}
        };
        std::vector<double> fill(1111, 160.0);
        output["all160Statistics"] = {
            {"median", median_TL1D(fill.data(), 160.0, 160.0, 1.0, fill.size())},
            {"sampleStandardDeviation", standardDeviation(fill.data(), fill.size(), 160.0)}
        };
        if (argc == 2) {
            std::ifstream stream(argv[1]);
            nlohmann::json report;
            stream >> report;
            const int rays = report.at("parsed").at(0).at("numRays");
            auto results = nlohmann::json::array();
            for (const auto& role : report.at("roleResults")) {
                for (const auto& direction : role.at("directions")) {
                    std::vector<double> values;
                    for (const auto& row : direction.at("tlDbDepthRange")) {
                        for (const auto& cell : row) {
                            const double value = cell.get<double>();
                            if (!std::isfinite(value)) {
                                throw std::runtime_error("原统计探针只接受已完成TL转换的有限矩阵");
                            }
                            values.push_back(value);
                        }
                    }
                    if (values.empty()) {
                        continue;
                    }
                    const double minimum = *std::min_element(values.begin(), values.end());
                    const double median = median_TL1D(values.data(), minimum, 160.0, 1.0, values.size());
                    const double deviation = standardDeviation(values.data(), values.size(), 160.0);
                    const double beforeRound = median + 0.75 * deviation;
                    const double rounded = 10.0 * std::round(beforeRound / 10.0);
                    results.push_back(
                        {{"role", role.at("role")},
                         {"valueCount", values.size()},
                         {"minimum", minimum},
                         {"median", median},
                         {"sampleStandardDeviation", deviation},
                         {"beforeRound", beforeRound},
                         {"rounded", rounded},
                         {"rays", rays},
                         {"displayIfCalculated", rounded - (rays < 1000 ? 60.0 : 50.0)},
                         {"reportedDisplay", direction.at("displayMinimumDb")}}
                    );
                }
            }
            output["statistics"] = std::move(results);
        } else if (argc != 1) {
            throw std::runtime_error("用法：OriginalBranchProbe [原Report.json]");
        }
        std::cout << output.dump(2) << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

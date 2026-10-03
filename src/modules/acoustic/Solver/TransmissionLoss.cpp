#include "TransmissionLoss.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numeric>
#include <stdexcept>

namespace dcp::acoustic {
namespace {
int ReflectIndex(int index, int count)
{
    // 重复镜像修正原一/两点坐标轴越界；普通网格与原一次镜像完全相同。
    const int period = 2 * count;
    index %= period;
    if (index < 0) {
        index += period;
    }
    return index < count ? index : period - index - 1;
}
void SmoothIntensity(std::vector<double>& values, int rows, int columns)
{
    std::array<double, 7> kernel{};
    double total = 0.0;
    for (int index = -3; index <= 3; ++index) {
        const double value = std::exp(-(index * index) / 2.0);
        kernel[static_cast<std::size_t>(index + 3)] = value;
        total += value;
    }
    for (auto& value : kernel) {
        value /= total;
    }
    std::vector<double> temporary(values.size());
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            double value = 0.0;
            for (int offset = -3; offset <= 3; ++offset) {
                value += values[static_cast<std::size_t>(row) * columns + ReflectIndex(column + offset, columns)] *
                         kernel[static_cast<std::size_t>(offset + 3)];
            }
            temporary[static_cast<std::size_t>(row) * columns + column] = value;
        }
    }
    for (int column = 0; column < columns; ++column) {
        for (int row = 0; row < rows; ++row) {
            double value = 0.0;
            for (int offset = -3; offset <= 3; ++offset) {
                value += temporary[static_cast<std::size_t>(ReflectIndex(row + offset, rows)) * columns + column] *
                         kernel[static_cast<std::size_t>(offset + 3)];
            }
            values[static_cast<std::size_t>(row) * columns + column] = value;
        }
    }
}
double DisplayThreshold(const std::vector<double>& values, double minimum, std::size_t rayCount)
{
    constexpr double kExcludedTl = 160.0;
    std::vector<double> filtered;
    filtered.reserve(values.size());
    double maximum = values.front();
    for (const auto value : values) {
        if (value != kExcludedTl) {
            filtered.push_back(value);
            maximum = std::max(maximum, value);
        }
    }
    const auto binsValue = std::floor(maximum - minimum) + 1.0;
    if (!std::isfinite(binsValue) || binsValue < 1.0 || binsValue > 1000000.0) {
        throw std::runtime_error("TL 显示统计范围无效");
    }
    std::vector<std::size_t> histogram(static_cast<std::size_t>(binsValue));
    for (const auto value : filtered) {
        const auto index = static_cast<std::size_t>(std::clamp(value, minimum, maximum) - minimum);
        ++histogram[index];
    }
    double median = minimum;
    if (!filtered.empty()) {
        const auto firstMiddle = (filtered.size() - 1) / 2;
        const auto secondMiddle = filtered.size() / 2;
        std::size_t count = 0;
        std::size_t firstIndex = 0;
        bool firstFound = false;
        for (std::size_t index = 0; index < histogram.size(); ++index) {
            count += histogram[index];
            if (!firstFound && count > firstMiddle) {
                firstIndex = index;
                firstFound = true;
            }
            if (firstFound && count > secondMiddle) {
                median = minimum + (static_cast<double>(firstIndex) + static_cast<double>(index)) / 2.0;
                break;
            }
        }
    }
    double deviation = 0.0;
    if (filtered.size() > 1) {
        const double mean =
            std::accumulate(filtered.begin(), filtered.end(), 0.0) / static_cast<double>(filtered.size());
        double variance = 0.0;
        for (const auto value : filtered) {
            variance += (value - mean) * (value - mean);
        }
        deviation = std::sqrt(variance / static_cast<double>(filtered.size() - 1));
    }
    const double offset = rayCount < 1000 ? 60.0 : 50.0;
    return 10.0 * std::round((median + 0.75 * deviation) / 10.0) - offset;
}
}  // namespace

TransmissionLoss ConvertTransmissionLoss(const std::vector<std::complex<float>>& pressure, std::size_t rows,
                                         std::size_t columns, std::size_t rayCount)
{
    TransmissionLoss result;
    result.tlDb.resize(pressure.size());
    for (std::size_t index = 0; index < pressure.size(); ++index) {
        const float intensity = std::abs(pressure[index]) * std::abs(pressure[index]);
        result.tlDb[index] = intensity;
    }
    SmoothIntensity(result.tlDb, static_cast<int>(rows), static_cast<int>(columns));
    for (auto& value : result.tlDb) {
        float amplitude = static_cast<float>(std::sqrt(value));
        if (!std::isfinite(amplitude)) {
            amplitude = 1e-6f;
        } else if (amplitude < 1e-8f) {
            amplitude = 1e-8f;
        }
        const float tl = static_cast<float>(-20.0 * std::log10(amplitude));
        value = tl;
    }
    result.minTlDb = *std::min_element(result.tlDb.begin(), result.tlDb.end());
    result.displayMinTlDb = DisplayThreshold(result.tlDb, result.minTlDb, rayCount);
    return result;
}
}  // namespace dcp::acoustic

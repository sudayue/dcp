#include "FastAcoustic.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <limits>
#include <stdexcept>

#include "FastAcousticInternal.h"
#include "ThreadPool.h"
#include "bhc_interface.h"

std::vector<double> CalculateFastAcousticTl(const bhc_interface& interface)
{
    const auto& params = interface.getParams_const();
    const auto& output = interface.getOutput_const();
    const int depthCount = params.Pos->NRz_per_range;
    const int rangeCount = params.Pos->NRr;
    std::vector<double> tl(static_cast<std::size_t>(depthCount) * rangeCount);
    // 保留原 Bellhop 的 float 声强、Gaussian 与 float TL -> double 输出顺序。
    const bool useVerticalArray = params.txVerticalArray.enable && !output.u_VerticalArray.empty();
    if (!useVerticalArray && !output.u_AllSources) {
        throw std::runtime_error("Bellhop 运行结果未生成 TL 声场");
    }
    for (std::size_t index = 0; index < tl.size(); ++index) {
        const std::complex<float> pressure =
            useVerticalArray ? output.u_VerticalArray[index] : output.u_AllSources[index];
        const float intensity = std::abs(pressure) * std::abs(pressure);
        tl[index] = intensity;
    }
    imgaussfilt2D_double(tl.data(), tl.data(), depthCount, rangeCount, 1.0, 0);
    for (double& value : tl) {
        float amplitude = std::sqrt(value);
        if (!std::isfinite(amplitude)) {
            amplitude = 1.0e-6f;
        } else if (amplitude < 1.0e-8f) {
            amplitude = 1.0e-8f;
        }
        const float tlValue = -20.0 * log10(amplitude);
        value = tlValue;
    }
    return tl;
}

bool FastAcoustic_HfmReverb(
    const char* inputJson, std::vector<std::vector<ReverbRayEvent>>& events, std::string& message
)
{
    events.clear();
    try {
        if (!inputJson)
            throw std::invalid_argument("HFM 输入文件名不能为空");
        std::ifstream stream(inputJson);
        if (!stream)
            throw std::runtime_error("无法打开 HFM 输入文件");
        const auto input = nlohmann::json::parse(stream);
        const auto mode = input.value("RunType", std::string());
        if (mode != "HfmReverb" && mode != "HFMReverb") {
            throw std::invalid_argument("HFM 文件入口要求 HfmReverb 模式");
        }
        const int threads = input.value("NumThreads", 1);
        if (threads <= 0)
            throw std::invalid_argument("求解线程数必须为正");
        ThreadPool pool(static_cast<std::size_t>(threads));
        bhc_interface interface(pool);
        interface.from_json_value(input);
        interface.run();
        events = std::move(interface.getOutput().allReverbEventsFromRay);
        message.clear();
        return true;
    } catch (const std::exception& error) {
        message = error.what();
        return false;
    }
}

std::size_t FastAcoustic(
    const char* inputJson, double* tlOut, int& depthCount, int& rangeCount, std::string, std::string, int
)
{
    if (!inputJson || !tlOut) {
        throw std::invalid_argument("FastAcoustic：需要输入文件名和输出缓冲区");
    }
    std::ifstream file(inputJson);
    if (!file) {
        throw std::runtime_error(std::string("FastAcoustic：无法打开文件：") + inputJson);
    }
    nlohmann::json input;
    file >> input;
    if (input.value("ModelCode", 14) == 19 || input.value("ModelCode", 14) == 20 ||
        (input.contains("LocalTL") && input.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop")) {
        throw std::invalid_argument("此入口仅支持 Bellhop");
    }
    bhc_interface interface;
    interface.from_json_value(input);
    const int threads = interface.getNumThreads();
    if (threads <= 0) {
        throw std::invalid_argument("FastAcoustic：求解线程数必须为正");
    }
    ThreadPool pool(static_cast<std::size_t>(threads));
    interface.setThreadPool(pool);
    interface.run();
    const auto result = CalculateFastAcousticTl(interface);
    std::copy(result.begin(), result.end(), tlOut);
    depthCount = interface.getParams_const().Pos->NRz_per_range;
    rangeCount = interface.getParams_const().Pos->NRr;
    return 0;
}

void imgaussfilt2D_double(const double* input, double* output, int rows, int cols, double sigma, int kernelSize)
{
    if (!input || !output || rows <= 0 || cols <= 0 || !std::isfinite(sigma) || sigma <= 0) {
        throw std::invalid_argument("Bellhop Gaussian 输入或网格不合法");
    }
    if (kernelSize <= 0) {
        const double automaticSize = std::ceil(6 * sigma);
        if (automaticSize > std::numeric_limits<int>::max()) {
            throw std::length_error("Bellhop Gaussian 核大小超出整数表示范围");
        }
        kernelSize = std::max(3, static_cast<int>(automaticSize));
        if (kernelSize % 2 == 0)
            ++kernelSize;
    }
    if (kernelSize % 2 == 0) {
        throw std::invalid_argument("Bellhop Gaussian 核大小不合法");
    }
    const int half = kernelSize / 2;
    std::vector<double> kernel(kernelSize);
    double sum = 0;
    for (int index = -half; index <= half; ++index) {
        const double coordinate = index;
        const double value = std::exp(-(coordinate * coordinate) / (2 * sigma * sigma));
        kernel[index + half] = value;
        sum += value;
    }
    for (double& value : kernel)
        value /= sum;
    if (static_cast<std::size_t>(rows) > std::numeric_limits<std::size_t>::max() / cols) {
        throw std::length_error("Bellhop Gaussian 网格大小溢出");
    }
    std::vector<double> temporary(static_cast<std::size_t>(rows) * cols);
    // 周期为 2*N 的镜像扩展，小网格同样得到有效坐标。
    const auto reflect = [](std::int64_t position, int length) {
        const std::int64_t period = 2 * static_cast<std::int64_t>(length);
        position %= period;
        if (position < 0)
            position += period;
        return static_cast<std::size_t>(position < length ? position : period - position - 1);
    };
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < cols; ++column) {
            double value = 0;
            for (int offset = -half; offset <= half; ++offset)
                value += input
                             [static_cast<std::size_t>(row) * cols +
                              reflect(static_cast<std::int64_t>(column) + offset, cols)] *
                         kernel[offset + half];
            temporary[static_cast<std::size_t>(row) * cols + column] = value;
        }
    }
    for (int column = 0; column < cols; ++column) {
        for (int row = 0; row < rows; ++row) {
            double value = 0;
            for (int offset = -half; offset <= half; ++offset)
                value += temporary[reflect(static_cast<std::int64_t>(row) + offset, rows) * cols + column] *
                         kernel[offset + half];
            output[static_cast<std::size_t>(row) * cols + column] = value;
        }
    }
}

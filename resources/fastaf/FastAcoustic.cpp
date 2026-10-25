#include "FastAcoustic.h"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <limits>
#include <memory>
#include <stdexcept>

#include "FastAcousticInternal.h"
#include "ThreadPool.h"
#include "bhc_interface.h"

namespace {
FastAcousticLocalResult MakeTlResult(const bhc_interface& interface)
{
    const auto& params = interface.getParams_const();
    const auto& output = interface.getOutput_const();
    FastAcousticLocalResult result;
    result.NRz = static_cast<std::uint32_t>(params.Pos->NRz_per_range);
    result.NRr = static_cast<std::uint32_t>(params.Pos->NRr);
    result.NumThreads = static_cast<std::uint32_t>(interface.getNumThreads());
    result.TLout.resize(static_cast<std::size_t>(result.NRz) * result.NRr);
    double* TLout = result.TLout.data();
    // 保留原 Bellhop 的 float 声强、Gaussian 与 float TL -> double 输出顺序。
    const bool useVerticalArray = params.txVerticalArray.enable && !output.u_VerticalArray.empty();
    if (!useVerticalArray && !output.u_AllSources) {
        throw std::runtime_error("Bellhop 运行结果未生成 TL 声场");
    }
    for (std::uint32_t depth = 0; depth < result.NRz; ++depth) {
        for (std::uint32_t range = 0; range < result.NRr; ++range) {
            const std::size_t address = static_cast<std::size_t>(depth) * result.NRr + range;
            const std::complex<float> pressure =
                useVerticalArray ? output.u_VerticalArray[address] : output.u_AllSources[address];
            const float intensity = std::abs(pressure) * std::abs(pressure);
            TLout[address] = intensity;
        }
    }
    imgaussfilt2D_double(TLout, TLout, static_cast<int>(result.NRz), static_cast<int>(result.NRr), 1.0, 0);
    for (double& value : result.TLout) {
        float amplitude = std::sqrt(value);
        if (!std::isfinite(amplitude)) {
            amplitude = 1.0e-6f;
        } else if (amplitude < 1.0e-8f) {
            amplitude = 1.0e-8f;
        }
        const float tl = -20.0 * log10(amplitude);
        value = tl;
    }
    return result;
}

struct GaussianGrid
{
    int rows;
    int cols;
    double sigma;
    int kernelSize;
};
FastAcousticStatus GaussianFilter(const double* input, double* output, GaussianGrid grid, std::string& message);
}  // namespace

FastAcousticStatus FastAcousticLocal(
    const nlohmann::json& input, ThreadPool& pool, FastAcousticLocalResult& output, std::string& message
)
{
    try {
        const auto mode = input.value("RunType", std::string("Coherent"));
        Run_Mode runMode;
        if (mode == "Coherent") {
            runMode = Run_Mode::MODE_C_Coherent_TL;
        } else if (mode == "Incoherent") {
            runMode = Run_Mode::MODE_I_Incoherent_TL;
        } else if (mode == "SemiCoherent") {
            runMode = Run_Mode::MODE_S_SemiCoherent_TL;
        } else {
            message = "Bellhop 内存结果入口仅支持 Coherent/Incoherent/SemiCoherent TL";
            return FastAcousticStatus::kInvalidArgument;
        }
        if (input.value("ModelCode", 14) == 19 || input.value("ModelCode", 14) == 20 ||
            (input.contains("LocalTL") && input.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop")) {
            message = "此入口仅支持 Bellhop";
            return FastAcousticStatus::kInvalidArgument;
        }
        const int requestedThreads = input.value("NumThreads", 1);
        if (requestedThreads <= 0) {
            message = "Bellhop 求解线程数必须为正";
            return FastAcousticStatus::kInvalidArgument;
        }
        bhc_interface interface(pool);
        // 原解析器在 NumRays=0 时按运行模式估算声线数，缺省 TL 模式必须先于解析建立。
        interface.set_RunMode(runMode);
        interface.from_json_value(input);
        if (interface.params->freqinfo->Nfreq != 1 ||
            interface.params->Beam->GridType != Grid_Mode::MODE_R_Rectangular) {
            message = "Bellhop 内存结果入口仅支持单频矩形 TL 场";
            return FastAcousticStatus::kInvalidArgument;
        }
        const auto threads = std::min(static_cast<std::size_t>(requestedThreads), pool.Size());
        interface.setNumThreads(static_cast<int>(threads));
        interface.run();
        output = MakeTlResult(interface);
        message.clear();
        return FastAcousticStatus::kSucceeded;
    } catch (const nlohmann::json::exception& error) {
        message = std::string("Bellhop JSON 字段不合法：") + error.what();
        return FastAcousticStatus::kInvalidArgument;
    } catch (const std::invalid_argument& error) {
        message = error.what();
        return FastAcousticStatus::kInvalidArgument;
    } catch (const std::length_error& error) {
        message = error.what();
        return FastAcousticStatus::kUnavailable;
    } catch (const std::bad_alloc&) {
        message = "Bellhop 断面内存分配失败";
        return FastAcousticStatus::kUnavailable;
    } catch (const std::exception& error) {
        message = error.what();
        return FastAcousticStatus::kExecutionFailed;
    }
}

FastAcousticStatus FastAcousticRun(
    const nlohmann::json& input, ThreadPool& pool, FastAcousticResult& result, std::string& message
)
{
    try {
        const auto mode = input.value("RunType", std::string("Coherent"));
        const std::vector<std::string> modes{
            "Coherent", "Incoherent", "SemiCoherent",   "CoherentReverb",   "IncoherentReverb", "SemiCoherentReverb",
            "Ray",      "LightRay",   "LightweightRay", "ReverbRay",        "HfmReverb",        "HFMReverb",
            "Arrivals", "EigenRay",   "EigenArrivals",  "EigenRayArrivals", "ArrivalsEigenRay"
        };
        if (std::find(modes.begin(), modes.end(), mode) == modes.end()) {
            throw std::invalid_argument("Bellhop 运行模式尚未接入");
        }
        if (input.value("ModelCode", 14) == 19 || input.value("ModelCode", 14) == 20 ||
            (input.contains("LocalTL") && input.at("LocalTL").value("Backend", std::string("Bellhop")) != "Bellhop")) {
            throw std::invalid_argument("此入口仅支持 Bellhop");
        }
        const int requested = input.value("NumThreads", 1);
        if (requested <= 0)
            throw std::invalid_argument("Bellhop 求解线程数必须为正");
        bhc_interface interface(pool);
        interface.set_RunMode(Run_Mode::MODE_C_Coherent_TL);
        interface.from_json_value(input);
        const auto& params = interface.getParams_const();
        const bool ray = params.Beam->RunType == Run_Mode::MODE_R_Ray;
        if (!ray && params.Beam->GridType != Grid_Mode::MODE_R_Rectangular) {
            throw std::invalid_argument("当前场及到达结果仅接入原核矩形网格");
        }
        interface.setNumThreads(static_cast<int>(std::min(static_cast<std::size_t>(requested), pool.Size())));
        interface.run();
        const auto actualMode = params.Beam->RunType;
        const bool field = actualMode == Run_Mode::MODE_C_Coherent_TL || actualMode == Run_Mode::MODE_I_Incoherent_TL ||
                           actualMode == Run_Mode::MODE_S_SemiCoherent_TL;
        FastAcousticLocalResult tl;
        const FastAcousticLocalResult* tlView = nullptr;
        if (field && params.freqinfo->Nfreq == 1) {
            tl = MakeTlResult(interface);
            tlView = &tl;
        }
        auto completed = BuildFastAcousticResult(interface, tlView);
        completed.blocks.front().metadata["run_type"] = mode;
        result = std::move(completed);
        message.clear();
        return FastAcousticStatus::kSucceeded;
    } catch (const nlohmann::json::exception& error) {
        message = error.what();
        return FastAcousticStatus::kInvalidArgument;
    } catch (const std::invalid_argument& error) {
        message = error.what();
        return FastAcousticStatus::kInvalidArgument;
    } catch (const std::bad_alloc&) {
        message = "Bellhop 完整结果内存分配失败";
        return FastAcousticStatus::kUnavailable;
    } catch (const std::length_error& error) {
        message = error.what();
        return FastAcousticStatus::kUnavailable;
    } catch (const std::exception& error) {
        message = error.what();
        return FastAcousticStatus::kExecutionFailed;
    }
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
    const auto result = MakeTlResult(interface);
    std::copy(result.TLout.begin(), result.TLout.end(), tlOut);
    depthCount = static_cast<int>(result.NRz);
    rangeCount = static_cast<int>(result.NRr);
    return 0;
}

namespace {
FastAcousticStatus GaussianFilter(const double* input, double* output, GaussianGrid grid, std::string& message)
{
    if (!input || !output || grid.rows <= 0 || grid.cols <= 0 || !std::isfinite(grid.sigma) || grid.sigma <= 0) {
        message = "Bellhop Gaussian 输入或网格不合法";
        return FastAcousticStatus::kInvalidArgument;
    }
    int kernelSize = grid.kernelSize;
    if (kernelSize <= 0) {
        const double automaticSize = std::ceil(6 * grid.sigma);
        if (automaticSize > std::numeric_limits<int>::max()) {
            message = "Bellhop Gaussian 核大小超出整数表示范围";
            return FastAcousticStatus::kUnavailable;
        }
        kernelSize = std::max(3, static_cast<int>(automaticSize));
        if (kernelSize % 2 == 0)
            ++kernelSize;
    }
    if (kernelSize % 2 == 0) {
        message = "Bellhop Gaussian 核大小不合法";
        return FastAcousticStatus::kInvalidArgument;
    }
    const int half = kernelSize / 2;
    std::vector<double> kernel(kernelSize);
    double sum = 0;
    for (int index = -half; index <= half; ++index) {
        const double coordinate = index;
        const double value = std::exp(-(coordinate * coordinate) / (2 * grid.sigma * grid.sigma));
        kernel[index + half] = value;
        sum += value;
    }
    for (double& value : kernel)
        value /= sum;
    const auto rows = static_cast<std::size_t>(grid.rows);
    const auto cols = static_cast<std::size_t>(grid.cols);
    if (rows > std::numeric_limits<std::size_t>::max() / cols) {
        message = "Bellhop Gaussian 网格大小溢出";
        return FastAcousticStatus::kUnavailable;
    }
    std::vector<double> temporary(rows * cols);
    // 周期为 2*N 的镜像扩展，小网格同样得到有效坐标。
    const auto reflect = [](std::int64_t position, int length) {
        const std::int64_t period = 2 * static_cast<std::int64_t>(length);
        position %= period;
        if (position < 0)
            position += period;
        return static_cast<std::size_t>(position < length ? position : period - position - 1);
    };
    for (int row = 0; row < grid.rows; ++row) {
        for (int column = 0; column < grid.cols; ++column) {
            double value = 0;
            for (int offset = -half; offset <= half; ++offset)
                value += input
                             [static_cast<std::size_t>(row) * grid.cols +
                              reflect(static_cast<std::int64_t>(column) + offset, grid.cols)] *
                         kernel[offset + half];
            temporary[static_cast<std::size_t>(row) * grid.cols + column] = value;
        }
    }
    for (int column = 0; column < grid.cols; ++column) {
        for (int row = 0; row < grid.rows; ++row) {
            double value = 0;
            for (int offset = -half; offset <= half; ++offset)
                value += temporary[reflect(static_cast<std::int64_t>(row) + offset, grid.rows) * grid.cols + column] *
                         kernel[offset + half];
            output[static_cast<std::size_t>(row) * grid.cols + column] = value;
        }
    }
    return FastAcousticStatus::kSucceeded;
}

}  // namespace

void imgaussfilt2D_double(const double* input, double* output, int rows, int cols, double sigma, int kernelSize)
{
    std::string message;
    const auto status = GaussianFilter(input, output, {rows, cols, sigma, kernelSize}, message);
    if (status == FastAcousticStatus::kInvalidArgument) {
        throw std::invalid_argument(message);
    }
    if (status == FastAcousticStatus::kUnavailable) {
        throw std::length_error(message);
    }
}

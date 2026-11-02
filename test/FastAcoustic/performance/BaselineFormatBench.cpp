#include <limits>
#include <utility>

#include <nlohmann/json.hpp>

#include "AcousticResultCodec.h"
#include "BaselineBtlCodec.h"
#include "FastAcoustic.h"
#include "FormatBenchmark.h"

namespace {
using format_benchmark::Data;
using format_benchmark::Output;
namespace codec = dcp::fast_acoustic_result;
template <typename TValue>
void Add(
    FastAcousticResultBlock& block, std::string name, std::vector<std::uint64_t> shape, std::vector<TValue> values,
    std::string unit = "native"
)
{
    block.metadata["units"][name] = std::move(unit);
    block.columns.push_back({std::move(name), std::move(shape), std::move(values)});
}
FastAcousticResult PrepareMultiple(Data& data)
{
    FastAcousticResult result;
    result.numThreads = 1;
    FastAcousticResultBlock coordinates{FastAcousticBlockType::kMetadata};
    coordinates.metadata = {
        {"num_threads", 1},
        {"run_type", "Coherent"},
        {"frequency_hz", 1000},
        {"source_count", 1},
        {"depth_count", data.depthCount},
        {"range_count", data.rangeCount},
        {"velocity", "not_computed"},
        {"eigen_association", "not_retained"},
        {"complex_order", "real_imag"},
        {"bounce_ray_count", 0}
    };
    Add(coordinates, "sourceDepths", {1}, std::move(data.sourceDepths), "m");
    Add(coordinates, "receiverDepths", {data.depthCount}, std::move(data.depths), "m");
    Add(coordinates, "receiverRanges", {data.rangeCount}, std::move(data.ranges), "m");
    Add(coordinates, "launchAngles", {1}, std::move(data.angles), "rad");
    Add(coordinates, "frequencies", {1}, std::move(data.frequencies), "Hz");
    Add(coordinates, "weights", {1}, std::move(data.weights), "1");
    result.blocks.push_back(std::move(coordinates));
    FastAcousticResultBlock tl{FastAcousticBlockType::kTl};
    tl.metadata = {{"selection", "first_source"}, {"units", {{"TL", "dB"}}}};
    Add(tl, "TL", {data.depthCount, data.rangeCount}, std::move(data.tl), "dB");
    result.blocks.push_back(std::move(tl));
    FastAcousticResultBlock field{FastAcousticBlockType::kField};
    field.metadata = {{"role", "source_field"}, {"quantity", "normalized_complex_pressure"}};
    Add(field, "values", {1, data.depthCount, data.rangeCount, 2}, std::move(data.field));
    result.blocks.push_back(std::move(field));
    return result;
}
void ValidateFinite(const FastAcousticResult& result)
{
    const auto finite = [](const auto& values) {
        return std::all_of(values.begin(), values.end(), [](double value) { return std::isfinite(value); });
    };
    for (const auto& coordinate : result.blocks.front().columns) {
        if (!finite(std::get<std::vector<double>>(coordinate.values))) {
            throw std::runtime_error("旧多结果坐标含非有限数值");
        }
    }
    if (!finite(std::get<std::vector<double>>(result.blocks[1].columns.front().values))) {
        throw std::runtime_error("旧多结果TL含非有限数值");
    }
}
void PrepareLegacyContext(const std::string& request, const Data& data)
{
    const auto input = nlohmann::json::parse(request);
    if (input.at("RecvDepth").at("NRz").get<std::uint32_t>() != data.depthCount ||
        input.at("RecvRange").at("NRr").get<std::uint32_t>() != data.rangeCount)
        throw std::runtime_error("旧消费者请求网格不匹配");
    format_benchmark::KeepMemory(&input);
}
void DecodeMultiple(std::string_view bytes, const Data& data, Output& output)
{
    auto result = codec::Decode(bytes);
    if (result.blocks.size() != 3)
        throw std::runtime_error("旧多结果集合不一致");
    auto& tl = result.blocks[1].columns.front();
    if (tl.dimensions != std::vector<std::uint64_t>{data.depthCount, data.rangeCount}) {
        throw std::runtime_error("旧多结果TL网格不一致");
    }
    auto& values = std::get<std::vector<double>>(tl.values);
    ValidateFinite(result);
    output.tl.swap(values);
    output.field.swap(std::get<std::vector<float>>(result.blocks[2].columns.front().values));
}
}  // namespace
int main(int argc, char** argv)
{
    try {
        if (argc != 3 && argc != 4)
            throw std::invalid_argument("用法：旧格式基准 <small|large|multiple> <轮数>");
        auto data = format_benchmark::MakeData(argv[1]);
        const auto request = format_benchmark::ContextJson(data);
        const auto iterations = static_cast<std::size_t>(std::stoull(argv[2]));
        if (iterations == 0)
            throw std::invalid_argument("轮数必须为正");
        if (argc == 4) {
            if (std::string_view(argv[3]) != "prepare" || !data.multiple) {
                throw std::invalid_argument("整理探针需要 multiple prepare");
            }
            return format_benchmark::RunPreparation(
                data,
                [&] {
                    // 模拟原生数组仍存活时，旧 BuildFastAcousticResult 复制到拥有的通用列。
                    auto copied = data;
                    return PrepareMultiple(copied);
                },
                [&](const FastAcousticResult& result) {
                    const auto& tl = std::get<std::vector<double>>(result.blocks[1].columns.front().values);
                    const auto& field = std::get<std::vector<float>>(result.blocks[2].columns.front().values);
                    if (tl != data.tl || field != data.field)
                        throw std::runtime_error("旧整理改变了逻辑数值");
                    return codec::EncodedSize(result);
                },
                iterations
            );
        }
        if (data.multiple) {
            const auto result = PrepareMultiple(data);
            return format_benchmark::Run(
                data,
                [&] {
                    ValidateFinite(result);
                    return codec::Encode(result, 256 * 1024 * 1024);
                },
                [&](std::string_view bytes, Output& output) { DecodeMultiple(bytes, data, output); }, iterations,
                [&] { PrepareLegacyContext(request, data); }
            );
        }
        const FastAcousticLocalResult result{data.depthCount, data.rangeCount, 1, std::move(data.tl)};
        return format_benchmark::Run(
            data, [&] { return baseline_btl::EncodeResult(result, 256 * 1024 * 1024); },
            [&](std::string_view bytes, Output& output) {
                baseline_btl::DecodeBtl1Field(bytes, data.depthCount, data.rangeCount, output.tl.data());
                // 新 codec 会检查有限值；补齐同等检查，避免把省略检查当作旧格式性能。
                if (!std::all_of(output.tl.begin(), output.tl.end(), [](double value) {
                        return std::isfinite(value);
                    })) {
                    throw std::runtime_error("旧TL含非有限数值");
                }
            },
            iterations, [&] { PrepareLegacyContext(request, data); }
        );
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

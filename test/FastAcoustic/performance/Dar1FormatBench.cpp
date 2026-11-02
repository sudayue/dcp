#include <span>

#include <nlohmann/json.hpp>

#include "AcousticJsonWriter.h"
#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"
#include "FormatBenchmark.h"

namespace {
namespace codec = dcp::fast_acoustic_result;
using format_benchmark::Data;
using format_benchmark::Output;
struct Prepared
{
    codec::RequestContext context;
    std::size_t bytes = 0;
    std::span<const double> tl;
    std::span<const float> field;
};
Prepared Prepare(const Data& data)
{
    codec::RequestContext context;
    context.depthCount = data.depthCount;
    context.rangeCount = data.rangeCount;
    std::size_t bytes = data.tl.size() * sizeof(double);
    if (data.multiple) {
        context.parts = {codec::ResultKind::kTl, codec::ResultKind::kSourceFields, codec::ResultKind::kCoordinates};
        const auto coordinates = data.sourceDepths.size() + data.depths.size() + data.ranges.size() +
                                 data.angles.size() + data.frequencies.size() + data.weights.size();
        bytes += 9 + data.field.size() * sizeof(float) + 20 + coordinates * sizeof(double);
    }
    return {std::move(context), bytes, data.tl, data.field};
}
[[maybe_unused]] std::string Encode(const Data& data, const codec::RequestContext& context)
{
    const auto prepared = Prepare(data);
    codec::ResultWriter writer(prepared.bytes);
    writer.WriteValues(std::span<const double>(data.tl));
    if (data.multiple) {
        writer.Write<std::uint8_t>(0);
        writer.Write<std::uint32_t>(1);
        writer.Write<std::uint32_t>(1);
        constexpr std::size_t kFieldChunkFloats = 8192;
        const auto values = std::span<const float>(data.field);
        for (std::size_t offset = 0; offset < values.size(); offset += kFieldChunkFloats)
            writer.WriteValues(values.subspan(offset, std::min(kFieldChunkFloats, values.size() - offset)));
        for (const auto size :
             {data.sourceDepths.size(), data.depths.size(), data.ranges.size(), data.angles.size(),
              data.frequencies.size()})
            writer.Write(static_cast<std::uint32_t>(size));
        for (const auto* axis :
             {&data.sourceDepths, &data.depths, &data.ranges, &data.angles, &data.frequencies, &data.weights})
            writer.WriteValues(std::span<const double>(*axis));
    }
    auto bytes = writer.Finish();
    static_cast<void>(codec::Decode(bytes, context));
    return bytes;
}
[[maybe_unused]] void Decode(std::string_view bytes, const codec::RequestContext& context, Output& output)
{
    const auto result = codec::Decode(bytes, context);
    const auto* tl = result.Find(codec::ResultKind::kTl);
    if (!tl || tl->values.size() != output.tl.size() * sizeof(double))
        throw std::runtime_error("新结果TL网格不一致");
    std::memcpy(output.tl.data(), tl->values.data(), tl->values.size());
    if (!output.field.empty()) {
        const auto* field = result.Find(codec::ResultKind::kSourceFields);
        if (!field || field->values.size() != output.field.size() * sizeof(float))
            throw std::runtime_error("新结果源场不一致");
        std::memcpy(output.field.data(), field->values.data(), field->values.size());
    }
}
#ifdef DCP_BENCHMARK_JSON
std::string EncodeJson(const Data& data)
{
    using dcp::fast_acoustic_plugin::AcousticJsonWriter;
    AcousticJsonWriter writer(codec::kMaxResultBytes, [] {});
    writer.Object();
    writer.Key("RunType");
    writer.String("Coherent");
    writer.Key("tl");
    writer.Object();
    writer.Key("NRz");
    writer.Number(data.depthCount);
    writer.Key("NRr");
    writer.Number(data.rangeCount);
    writer.Key("selection");
    writer.String("first_source");
    writer.Key("TLout");
    writer.Array();
    for (double value : data.tl) {
        if (!std::isfinite(value))
            throw std::runtime_error("JSON TL非有限");
        writer.Number(value);
    }
    writer.End();
    writer.End();
    if (data.multiple) {
        writer.Key("source_fields");
        writer.Object();
        writer.Key("status");
        writer.String("available");
        writer.Key("NRz");
        writer.Number(data.depthCount);
        writer.Key("NRr");
        writer.Number(data.rangeCount);
        writer.Key("has_phase");
        writer.Boolean(true);
        writer.Key("values");
        writer.Array();
        writer.Array();
        writer.Array();
        for (std::size_t i = 0; i < data.field.size(); i += 2) {
            writer.Array();
            writer.Number(data.field[i]);
            writer.Number(data.field[i + 1]);
            writer.End();
        }
        writer.End();
        writer.End();
        writer.End();
        writer.End();
        writer.Key("coordinates");
        writer.Object();
        const std::array names{"sourceDepths", "receiverDepths", "receiverRanges",
                               "launchAngles", "frequencies",    "weights"};
        const std::array axes{&data.sourceDepths, &data.depths,      &data.ranges,
                              &data.angles,       &data.frequencies, &data.weights};
        for (std::size_t i = 0; i < axes.size(); ++i) {
            writer.Key(names[i]);
            writer.Array();
            for (double value : *axes[i]) {
                if (!std::isfinite(value))
                    throw std::runtime_error("JSON实际坐标非有限");
                writer.Number(value);
            }
            writer.End();
        }
        writer.End();
    }
    writer.End();
    return writer.Finish();
}
void DecodeJson(std::string_view bytes, const Data& data, Output& output)
{
    const auto result = nlohmann::json::parse(bytes);
    const auto& tl = result.at("tl");
    if (tl.at("NRz") != data.depthCount || tl.at("NRr") != data.rangeCount || tl.at("TLout").size() != output.tl.size())
        throw std::runtime_error("JSON TL网格不一致");
    for (std::size_t i = 0; i < output.tl.size(); ++i) {
        const double value = tl["TLout"][i].get<double>();
        if (!std::isfinite(value))
            throw std::runtime_error("JSON TL非有限");
        output.tl[i] = value;
    }
    if (data.multiple) {
        const auto& field = result.at("source_fields").at("values").at(0).at(0);
        if (field.size() * 2 != output.field.size())
            throw std::runtime_error("JSON源场网格不一致");
        for (std::size_t i = 0; i < field.size(); ++i) {
            output.field[i * 2] = field[i][0].get<float>();
            output.field[i * 2 + 1] = field[i][1].get<float>();
        }
        const std::array names{"sourceDepths", "receiverDepths", "receiverRanges",
                               "launchAngles", "frequencies",    "weights"};
        const std::array axes{&data.sourceDepths, &data.depths,      &data.ranges,
                              &data.angles,       &data.frequencies, &data.weights};
        for (std::size_t i = 0; i < names.size(); ++i) {
            const auto values = result.at("coordinates").at(names[i]).get<std::vector<double>>();
            if (values != *axes[i] || !std::ranges::all_of(values, [](double value) { return std::isfinite(value); }))
                throw std::runtime_error("JSON实际坐标不一致");
        }
    }
}
#endif
}  // namespace
int main(int argc, char** argv)
{
    try {
        if (argc != 3 && argc != 4)
            throw std::invalid_argument("用法：紧凑结果基准 <small|large|multiple> <样本数>");
        const auto data = format_benchmark::MakeData(argv[1]);
        const auto iterations = static_cast<std::size_t>(std::stoull(argv[2]));
        if (iterations == 0)
            throw std::invalid_argument("样本数必须为正");
        if (argc == 4) {
            if (std::string_view(argv[3]) != "prepare" || !data.multiple)
                throw std::invalid_argument("整理探针需要multiple prepare");
            return format_benchmark::RunPreparation(
                data, [&] { return Prepare(data); },
                [&](const Prepared& result) {
                    if (result.tl.data() != data.tl.data() || result.field.data() != data.field.data())
                        throw std::runtime_error("新整理没有借用原始数组");
                    return result.bytes;
                },
                iterations
            );
        }
        const auto request = format_benchmark::ContextJson(data);
        codec::RequestContext context;
        const auto parse = [&] { context = codec::ReadRequestContext(nlohmann::json::parse(request)); };
#ifdef DCP_BENCHMARK_JSON
        return format_benchmark::Run(
            data, [&] { return EncodeJson(data); },
            [&](std::string_view bytes, Output& output) { DecodeJson(bytes, data, output); }, iterations, parse
        );
#else
        return format_benchmark::Run(
            data, [&] { return Encode(data, context); },
            [&](std::string_view bytes, Output& output) { Decode(bytes, context, output); }, iterations, parse
        );
#endif
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

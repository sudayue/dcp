#include <span>
#include <utility>

#include <nlohmann/json.hpp>

#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"
#include "AcousticResultWriter.h"
#include "FormatBenchmark.h"

namespace {
namespace codec = fast_acoustic_result;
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
std::string Encode(const Data& data)
{
    const auto prepared = Prepare(data);
    codec::ResultWriter writer(prepared.bytes);
    writer.WriteValues<double>(data.tl.data(), data.tl.size());
    if (data.multiple) {
        writer.Write<std::uint8_t>(0);
        writer.Write<std::uint32_t>(1);
        writer.Write<std::uint32_t>(1);
        constexpr std::size_t kFieldChunkFloats = 8192;
        const auto values = std::span<const float>(data.field);
        for (std::size_t offset = 0; offset < values.size(); offset += kFieldChunkFloats)
            writer.WriteValues<float>(values.data() + offset, std::min(kFieldChunkFloats, values.size() - offset));
        for (const auto size :
             {data.sourceDepths.size(), data.depths.size(), data.ranges.size(), data.angles.size(),
              data.frequencies.size()})
            writer.Write(static_cast<std::uint32_t>(size));
        for (const auto* axis :
             {&data.sourceDepths, &data.depths, &data.ranges, &data.angles, &data.frequencies, &data.weights})
            writer.WriteValues<double>(axis->data(), axis->size());
    }
    return writer.Finish();
}
void Decode(std::string_view bytes, const codec::RequestContext& context, Output& output)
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
        return format_benchmark::Run(
            data, [&] { return Encode(data); },
            [&](std::string_view bytes, Output& output) { Decode(bytes, context, output); }, iterations, parse
        );
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

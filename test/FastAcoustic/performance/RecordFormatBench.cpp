#include <array>
#include <bit>
#include <cstring>

#include <nlohmann/json.hpp>

#include "AcousticJsonWriter.h"
#include "AcousticResultFormat.h"
#include "FormatBenchmark.h"
#ifdef DCP_BASELINE_RECORD
#include "AcousticResultCodec.h"
#else
#include "AcousticResultCodec.h"
#include "AcousticResultRequest.h"
#endif

namespace {
namespace codec = dcp::fast_acoustic_result;
using dcp::fast_acoustic_plugin::AcousticJsonWriter;
template <typename TRecord>
TRecord MakeRecord(std::size_t index)
{
    TRecord record;
    std::size_t column = 0;
    codec::VisitRecordFields(record, [&](std::string_view name, auto& field) {
        using TValue = std::remove_reference_t<decltype(field)>;
        if constexpr (std::is_floating_point_v<TValue>) {
            field = static_cast<TValue>(.25 + (index % 100) * .001 + column * .0001);
            if (name.find("Azim") != std::string_view::npos)
                field = std::numeric_limits<TValue>::quiet_NaN();
            if (name == "frequencyHz")
                field = static_cast<TValue>(1000);
        } else {
            field = static_cast<TValue>(index % 4);
            if (name == "sourceIndex" || name == "frequencyIndex")
                field = 0;
            if (name == "boundaryMediumValid" || name == "source")
                field = 1;
            if (name == "boundaryType")
                field = 'B';
        }
        ++column;
    });
    return record;
}
[[maybe_unused]] std::string_view ColumnName(std::string_view name)
{
    constexpr std::array pairs{
        std::pair{"numTopBnc", "NTopBnc"},
        std::pair{"numBotBnc", "NBotBnc"},
        std::pair{"srcDeclAngle", "SrcDeclAngle"},
        std::pair{"srcAzimAngle", "SrcAzimAngle"},
        std::pair{"rcvrDeclAngle", "RcvrDeclAngle"},
        std::pair{"rcvrAzimAngle", "RcvrAzimAngle"},
        std::pair{"amplitude", "A"},
        std::pair{"phase", "Phase"}
    };
    for (auto [key, value] : pairs)
        if (name == key)
            return value;
    return name;
}
#ifdef DCP_BASELINE_RECORD
template <typename TRecord>
FastAcousticResult Prepare(const std::vector<TRecord>& rows)
{
    FastAcousticResult result;
    result.numThreads = 1;
    FastAcousticResultBlock metadata{FastAcousticBlockType::kMetadata};
    metadata.metadata = {
        {"num_threads", 1},  {"run_type", std::is_same_v<TRecord, codec::EventRecord> ? "HfmReverb" : "Arrivals"},
        {"source_count", 1}, {"frequency_hz", 1000},
        {"depth_count", 1},  {"range_count", 1}
    };
    result.blocks.push_back(std::move(metadata));
    FastAcousticResultBlock block{
        std::is_same_v<TRecord, codec::EventRecord> ? FastAcousticBlockType::kEvents : FastAcousticBlockType::kArrivals
    };
    block.metadata = {{"order", "native_append_order_not_global_time"}};
    block.columns.push_back({"offsets", {2}, std::vector<std::uint64_t>{0, rows.size()}});
    if constexpr (std::is_same_v<TRecord, codec::ArrivalRecord>) {
        block.metadata = {
            {"max_arrivals_per_cell", rows.size()},
            {"truncation_status", "unknown"},
            {"order", "native_postprocess_order"},
            {"azimuth", "undefined_in_2d_nan"}
        };
        block.columns.push_back(
            {"MaxNPerSource", {1}, std::vector<std::int32_t>{static_cast<std::int32_t>(rows.size())}}
        );
    } else {
        block.metadata["role"] = "ray";
        block.metadata["pathLengthM"] = "native_estimate_time_times_local_speed";
        block.metadata["reflectionLossDb"] = "20log10_amp_after_over_before";
        block.metadata["volume_loss_fields"] = "not_computed_default_values";
    }
    TRecord sample;
    codec::VisitRecordFields(sample, [&](std::string_view name, const auto& field) {
        using TValue = std::remove_cvref_t<decltype(field)>;
        if constexpr (std::is_same_v<TRecord, codec::ArrivalRecord>) {
            if (name == "delayImag")
                return;
            if (name == "delayReal") {
                std::vector<double> values;
                values.reserve(rows.size() * 2);
                for (const auto& row : rows) {
                    values.push_back(row.delayReal);
                    values.push_back(row.delayImag);
                }
                block.metadata["units"]["delay"] = "s";
                block.columns.push_back({"delay", {rows.size(), 2}, std::move(values)});
                return;
            }
        }
        // 只定位Visit给出的已初始化标量字段，逐字段复制到列；不编码结构体padding。
        const auto offset = reinterpret_cast<const char*>(&field) - reinterpret_cast<const char*>(&sample);
        std::vector<TValue> values(rows.size());
        for (std::size_t i = 0; i < rows.size(); ++i)
            std::memcpy(&values[i], reinterpret_cast<const char*>(&rows[i]) + offset, sizeof(TValue));
        const std::string key(ColumnName(name));
        block.metadata["units"][key] = "native";
        block.columns.push_back({key, {rows.size()}, std::move(values)});
    });
    result.blocks.push_back(std::move(block));
    return result;
}
template <typename TRecord>
void Decode(std::string_view bytes, std::vector<TRecord>& output)
{
    const auto result = codec::Decode(bytes);
    if (result.blocks.size() != 2)
        throw std::runtime_error("旧记录集合不一致");
    const auto& block = result.blocks[1];
    const auto find = [&](std::string_view name) -> const FastAcousticColumn& {
        for (const auto& column : block.columns)
            if (column.name == name)
                return column;
        throw std::runtime_error("旧记录字段缺失");
    };
    const auto& ends = std::get<std::vector<std::uint64_t>>(find("offsets").values);
    if (ends != std::vector<std::uint64_t>{0, output.size()})
        throw std::runtime_error("旧记录分组不一致");
    TRecord sample;
    codec::VisitRecordFields(sample, [&](std::string_view name, const auto& field) {
        using TValue = std::remove_cvref_t<decltype(field)>;
        const auto offset = reinterpret_cast<const char*>(&field) - reinterpret_cast<const char*>(&sample);
        if constexpr (std::is_same_v<TRecord, codec::ArrivalRecord>) {
            if (name == "delayReal" || name == "delayImag") {
                const auto& values = std::get<std::vector<double>>(find("delay").values);
                if (values.size() != output.size() * 2)
                    throw std::runtime_error("旧到达复数长度不一致");
                for (std::size_t i = 0; i < output.size(); ++i) {
                    const double value = values[i * 2 + (name == "delayImag")];
                    std::memcpy(reinterpret_cast<char*>(&output[i]) + offset, &value, sizeof(value));
                }
                return;
            }
        }
        const auto& values = std::get<std::vector<TValue>>(find(ColumnName(name)).values);
        if (values.size() != output.size())
            throw std::runtime_error("旧记录列长度不一致");
        for (std::size_t i = 0; i < output.size(); ++i)
            std::memcpy(reinterpret_cast<char*>(&output[i]) + offset, &values[i], sizeof(TValue));
    });
}
#else
template <typename TRecord>
std::span<const TRecord> Prepare(const std::vector<TRecord>& rows)
{
    return rows;
}
template <typename TRecord>
std::string Encode(std::span<const TRecord> rows, const codec::RequestContext& context)
{
    codec::ResultWriter writer(8 + rows.size() * codec::RecordBytes<TRecord>());
    writer.Write<std::uint32_t>(1);
    writer.Write(static_cast<std::uint32_t>(rows.size()));
    for (const auto& row : rows)
        writer.WriteRecord(row);
    auto bytes = writer.Finish();
    static_cast<void>(codec::Decode(bytes, context));
    return bytes;
}
template <typename TRecord>
void Decode(std::string_view bytes, const codec::RequestContext& context, std::vector<TRecord>& output)
{
    const auto view = codec::Decode(bytes, context);
    const auto& part = view.parts.front();
    if (part.count != output.size() || part.groupCount != 1)
        throw std::runtime_error("新记录分组不一致");
    for (std::size_t i = 0; i < output.size(); ++i)
        output[i] = codec::ReadRecord<TRecord>(part.values, i * codec::RecordBytes<TRecord>());
}
#endif
#ifdef DCP_JSON_RECORD
template <typename TRecord>
std::string EncodeJson(std::span<const TRecord> rows)
{
    constexpr bool kEvents = std::is_same_v<TRecord, codec::EventRecord>;
    AcousticJsonWriter writer(codec::kMaxResultBytes, [] {});
    writer.Object();
    writer.Key("RunType");
    writer.String(kEvents ? "HfmReverb" : "Arrivals");
    writer.Key(kEvents ? "events" : "arrivals");
    writer.Object();
    writer.Key(kEvents ? "volume_loss" : "truncation");
    writer.String(kEvents ? "not_computed" : "unknown");
    writer.Key(kEvents ? "groups" : "values");
    writer.Array();
    writer.Array();
    if constexpr (!kEvents) {
        writer.Array();
        writer.Array();
    }
    for (const auto& row : rows)
        writer.Record(row);
    if constexpr (!kEvents) {
        writer.End();
        writer.End();
    }
    writer.End();
    writer.End();
    writer.End();
    writer.End();
    return writer.Finish();
}
template <typename TRecord>
void DecodeJson(std::string_view bytes, std::vector<TRecord>& output)
{
    const auto value = nlohmann::json::parse(bytes);
    const auto& records = [&]() -> const nlohmann::json& {
        if constexpr (std::is_same_v<TRecord, codec::EventRecord>)
            return value.at("events").at("groups").at(0);
        else
            return value.at("arrivals").at("values").at(0).at(0).at(0);
    }();
    if (records.size() != output.size())
        throw std::runtime_error("JSON记录数量不一致");
    for (std::size_t i = 0; i < output.size(); ++i)
        codec::VisitRecordFields(output[i], [&](std::string_view name, auto& field) {
            using TValue = std::remove_reference_t<decltype(field)>;
            const auto& cell = records[i].at(std::string(name));
            if constexpr (std::is_floating_point_v<TValue>) {
                if (cell == "NaN") {
                    field = std::numeric_limits<TValue>::quiet_NaN();
                    return;
                }
            }
            field = cell.template get<TValue>();
        });
}
#endif
template <typename TRecord>
int Run(std::size_t iterations)
{
    constexpr bool kEvents = std::is_same_v<TRecord, codec::EventRecord>;
    const std::size_t count = kEvents ? 8192 : 32768;
    // 两侧都保活同一逻辑的固定Record输入，生成在计时外；旧侧不再提前转列后释放输入。
    std::vector<TRecord> rows(count), output(count);
    for (std::size_t i = 0; i < count; ++i)
        rows[i] = MakeRecord<TRecord>(i);
    const std::string request = std::string("{\"RunType\":\"") + (kEvents ? "HfmReverb" : "Arrivals") +
                                "\",\"RecvDepth\":{\"NRz\":1},\"RecvRange\":{\"NRr\":1}}";
    codec::RequestContext context;
    const auto prepareContext = [&] {
        const auto input = nlohmann::json::parse(request);
#ifdef DCP_BASELINE_RECORD
        if (input.at("RecvDepth").at("NRz") != 1 || input.at("RecvRange").at("NRr") != 1)
            throw std::runtime_error("旧记录请求网格不一致");
        format_benchmark::KeepMemory(&input);
#else
        context = codec::ReadRequestContext(input);
#endif
        format_benchmark::KeepMemory(&context);
    };
#ifdef DCP_BASELINE_RECORD
    const auto encode = [&](const FastAcousticResult& prepared) { return codec::Encode(prepared, 256 * 1024 * 1024); };
    const auto decode = [&](std::string_view bytes) { Decode(bytes, output); };
#elif defined(DCP_JSON_RECORD)
    const auto encode = [&](std::span<const TRecord> prepared) { return EncodeJson(prepared); };
    const auto decode = [&](std::string_view bytes) { DecodeJson(bytes, output); };
#else
    const auto encode = [&](std::span<const TRecord> prepared) { return Encode(prepared, context); };
    const auto decode = [&](std::string_view bytes) { Decode(bytes, context, output); };
#endif
    std::string bytes;
    std::vector<std::uint64_t> contextNs, prepareNs, encodeNs, decodeNs, totalNs;
    contextNs.reserve(iterations);
    prepareNs.reserve(iterations);
    encodeNs.reserve(iterations);
    decodeNs.reserve(iterations);
    totalNs.reserve(iterations);
    const auto cycle = [&](bool collect) {
        const auto total = std::chrono::steady_clock::now();
        prepareContext();
        const auto contextTime = format_benchmark::Nanoseconds(total);
        std::uint64_t preparationTime = 0, encodingTime = 0, decodingTime = 0;
        {
            const auto started = std::chrono::steady_clock::now();
            auto prepared = Prepare(rows);
            format_benchmark::KeepMemory(&prepared);
            preparationTime = format_benchmark::Nanoseconds(started);
            const auto encoding = std::chrono::steady_clock::now();
            bytes = encode(prepared);
            format_benchmark::KeepMemory(bytes.data());
            encodingTime = format_benchmark::Nanoseconds(encoding);
            const auto decoding = std::chrono::steady_clock::now();
            decode(bytes);
            format_benchmark::KeepMemory(output.data());
            decodingTime = format_benchmark::Nanoseconds(decoding);
        }  // 本轮旧列及元数据释放计入total；新借用视图无拥有数组。
        const auto totalTime = format_benchmark::Nanoseconds(total);
        if (collect) {
            contextNs.push_back(contextTime);
            prepareNs.push_back(preparationTime);
            encodeNs.push_back(encodingTime);
            decodeNs.push_back(decodingTime);
            totalNs.push_back(totalTime);
        }
    };
    cycle(false);
    for (std::size_t i = 0; i < count; ++i) {
        const auto expected = MakeRecord<TRecord>(i);
        codec::VisitRecordFields(output[i], [&](std::string_view name, const auto& actual) {
            codec::VisitRecordFields(expected, [&](std::string_view expectedName, const auto& value) {
                if (name != expectedName)
                    return;
                using TActual = std::remove_cvref_t<decltype(actual)>;
                using TExpected = std::remove_cvref_t<decltype(value)>;
                if constexpr (std::is_same_v<TActual, TExpected>) {
                    if constexpr (std::is_floating_point_v<TActual>)
                        if (std::isnan(actual) && std::isnan(value))
                            return;
                    if (actual != value)
                        throw std::runtime_error("逐记录回填改变科学字段");
                }
            });
        });
    }
    for (unsigned i = 0; i < 16; ++i)
        cycle(false);
    for (std::size_t i = 0; i < iterations; ++i)
        cycle(true);
    std::cout << "{\"record_count\":" << count << ",\"logical_record_bytes\":" << count * codec::RecordBytes<TRecord>()
              << ",\"bytes\":" << bytes.size() << ",\"peak_rss_kib\":" << format_benchmark::PeakRssKiB()
              << ",\"context_ns\":";
    format_benchmark::WriteSamples(contextNs);
    std::cout << ",\"prepare_ns\":";
    format_benchmark::WriteSamples(prepareNs);
    std::cout << ",\"encode_ns\":";
    format_benchmark::WriteSamples(encodeNs);
    std::cout << ",\"decode_ns\":";
    format_benchmark::WriteSamples(decodeNs);
    std::cout << ",\"total_ns\":";
    format_benchmark::WriteSamples(totalNs);
    std::cout << "}\n";
    return 0;
}
}  // namespace
int main(int argc, char** argv)
{
    try {
        if (argc != 3)
            throw std::invalid_argument("用法：记录基准 <events|arrivals> <样本数>");
        const auto count = static_cast<std::size_t>(std::stoull(argv[2]));
        if (!count)
            throw std::invalid_argument("样本数必须为正");
        if (std::string_view(argv[1]) == "events")
            return Run<codec::EventRecord>(count);
        if (std::string_view(argv[1]) == "arrivals")
            return Run<codec::ArrivalRecord>(count);
        throw std::invalid_argument("记录场景未知");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
